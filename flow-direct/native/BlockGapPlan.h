// Model local spill candidates together, before physical assignment starts.
#ifndef PROJECT_FLOW_BLOCK_GAP_PLAN_H
#define PROJECT_FLOW_BLOCK_GAP_PLAN_H
#include "AllocationHints.h"
#include "GapFlow.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/Target/TargetMachine.h"

namespace llvm::project_flow {

class BlockGapPlan {
  using Anchor = std::pair<SlotIndex, SlotIndex>;
  DenseMap<Register, SmallVector<Anchor, 4>> rejected;

  struct Pool {
    SmallVector<MCPhysReg, 32> homes;
  };
  struct Range {
    Register reg;
    const LiveInterval *li;
    unsigned pool;
    MachineBasicBlock *local;
  };
  struct Choice {
    Register reg;
    Anchor anchors;
    GapArc gap;
  };

  static unsigned overlapCount(const TargetRegisterInfo &tri, MCPhysReg reg,
                               const Pool &pool) {
    return llvm::count_if(pool.homes, [&](MCPhysReg home) {
      return tri.regsOverlap(home, reg);
    });
  }

  // EAX/ECX/... and RAX/RCX/... measure the same set of storage locations.
  // Require a bijection, rather than combining a restricted class with its
  // full super-class or counting overlapping pairs as independent lanes.
  static bool equivalent(const TargetRegisterInfo &tri, const Pool &a,
                         const Pool &b) {
    if (a.homes.size() != b.homes.size())
      return false;
    auto matches = [&](const Pool &x, const Pool &y) {
      return llvm::all_of(x.homes, [&](MCPhysReg r) {
        return overlapCount(tri, r, y) == 1;
      });
    };
    return matches(a, b) && matches(b, a);
  }

  static bool foldedRead(const MachineInstr &mi, Register v,
                         const TargetInstrInfo &tii, bool x86) {
    if (!x86 || mi.getNumExplicitOperands() != 3 || !mi.getOperand(2).isReg() ||
        mi.getOperand(2).getReg() != v || !mi.getOperand(2).isUse() ||
        mi.getOperand(2).isTied() || !mi.getOperand(0).isReg() ||
        !mi.getOperand(1).isReg() || mi.getOperand(0).getReg() == v ||
        mi.getOperand(1).getReg() == v)
      return false;
    StringRef op = tii.getName(mi.getOpcode());
    if (!op.consume_back("32rr") && !op.consume_back("64rr"))
      return false;
    return op == "ADD" || op == "SUB" || op == "AND" || op == "OR" ||
           op == "XOR" || op == "IMUL";
  }

  static void appendGaps(const Range &r, MachineRegisterInfo &mri,
                         LiveIntervals &lis, const TargetInstrInfo &tii,
                         bool x86, bool priceReloads, std::int64_t weight,
                         unsigned loadWindow, unsigned sourceGapPenalty,
                         const VNInfo *stableSource,
                         const DenseMap<const MachineInstr *, unsigned> &number,
                         std::vector<Choice> &out) {
    if (!r.li->isSpillable() || r.li->hasSubRanges() ||
        mri.getRegClass(r.reg)->getCopyCost() < 0)
      return;
    for (const MachineOperand &mo : mri.reg_operands(r.reg))
      if (mo.isDebug() || mo.getSubReg() || mo.isUndef())
        return;
    SmallVector<const MachineInstr *, 16> uses;
    for (const MachineInstr &mi : mri.reg_nodbg_instructions(r.reg)) {
      if (!number.count(&mi) || mi.isInlineAsm() || mi.isCall() || mi.isBundled() ||
          mi.isMetaInstruction() || mi.isPHI() || mi.isTerminator())
        return;
      uses.push_back(&mi);
    }
    llvm::sort(uses, [&](const auto *a, const auto *b) {
      return number.lookup(a) < number.lookup(b);
    });
    uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
    if (uses.size() < 2)
      return;
    for (unsigned j = 1; j < uses.size(); ++j) {
      const MachineInstr &left = *uses[j - 1], &right = *uses[j];
      auto prev = left.readsWritesVirtualRegister(r.reg);
      auto next = right.readsWritesVirtualRegister(r.reg);
      if (!next.first)
        continue;
      SlotIndex a = lis.getInstructionIndex(left).getBaseIndex();
      SlotIndex b = lis.getInstructionIndex(right).getBaseIndex();
      auto segment = r.li->find(a.getDeadSlot());
      if (segment == r.li->end() || !segment->contains(a.getDeadSlot()) ||
          !segment->contains(b.getRegSlot(true)))
        continue;
      unsigned start = 2 * number.lookup(&left) + (prev.second ? 2 : 1);
      unsigned end = 2 * number.lookup(&right);
      if (start >= end)
        continue;
      const MachineInstr *definition =
          lis.getInstructionFromIndex(segment->valno->def);
      bool recomputable = segment->valno == stableSource ||
          (definition && tii.isTriviallyReMaterializable(*definition));
      // Quarter units: avoid a store plus a load; a legal folded scalar
      // read still accesses memory but costs less than a separate instruction.
      int benefit = (recomputable ? 0 : 4) +
                    (foldedRead(right, r.reg, tii, x86) ? 2 : priceReloads ? 8 : 4);
      if (x86 && segment->valno == stableSource)
        benefit += sourceGapPenalty;
      // A short gap buys little register time and can expose a stack
      // store-to-load dependency. Use the target load latency and issue
      // width to estimate how many instruction positions can overlap it.
      unsigned distance = number.lookup(&right) - number.lookup(&left);
      if (!recomputable && distance < loadWindow)
        benefit += llvm::divideCeil(4u * (loadWindow - distance), loadWindow);
      out.push_back({r.reg, {a, b}, {start, end, benefit * weight}});
    }
  }

public:
  unsigned NumGaps = 0, NumDropped = 0, NumPlans = 0;
  std::int64_t SpillCost = 0;

  void build(MachineFunction &mf, LiveIntervals &lis, RegisterClassInfo &classes,
             VirtRegMap &vrm, MachineBlockFrequencyInfo &frequencies,
             function_ref<const VNInfo *(const LiveInterval &)> stableSource,
             bool priceReloads = false, MCRegister unavailable = {}) {
    rejected.clear();
    NumGaps = NumDropped = NumPlans = 0;
    SpillCost = 0;
    auto &mri = mf.getRegInfo();
    const auto &tri = *mf.getSubtarget().getRegisterInfo();
    const auto &tii = *mf.getSubtarget().getInstrInfo();
    bool x86 = mf.getTarget().getTargetTriple().isX86();
    const auto &sched = mf.getSubtarget().getSchedModel();
    unsigned loadWindow = x86 ? sched.LoadLatency * sched.IssueWidth : 0;
    unsigned sourceGapPenalty = 0;
    if (x86 && mf.size() == 1) {
      unsigned instructions = 0, stores = 0;
      for (const auto &mi : mf.front()) {
        if (mi.isMetaInstruction() || mi.isCopy())
          continue;
        ++instructions;
        stores += mi.mayStore();
      }
      // Charge source reloads for competing with useful loads in the block.
      // If the store pipe already limits throughput, favor cuts that avoid
      // adding a stack store even when they reread an unchanged source.
      if (stores * sched.IssueWidth < instructions)
        sourceGapPenalty = 8;
    }
    std::vector<Pool> pools;
    std::vector<Range> ranges;
    for (unsigned i = 0; i < mri.getNumVirtRegs(); ++i) {
      Register v = Register::index2VirtReg(i);
      if (!lis.hasInterval(v) || mri.reg_nodbg_empty(v))
        continue;
      const auto &li = lis.getInterval(v);
      if (li.empty())
        continue;
      auto order = classes.getOrder(mri.getRegClass(v));
      Pool pool;
      if (vrm.hasPhys(v)) {
        pool.homes.push_back(vrm.getPhys(v));
      } else if (!llvm::project_flow::collectAllocationHints(tri, v, order, pool.homes, mf, &vrm)) {
        pool.homes.assign(order.begin(), order.end());
      }
      if (unavailable && !vrm.hasPhys(v) && !pool.homes.empty()) {
        llvm::erase_if(pool.homes, [&](MCPhysReg p) {
          return tri.regsOverlap(unavailable, p);
        });
        if (pool.homes.empty()) {
          SpillCost = std::numeric_limits<std::int64_t>::max();
          return;
        }
      }
      unsigned id = 0;
      for (; id < pools.size(); ++id)
        if (pools[id].homes == pool.homes || equivalent(tri, pools[id], pool))
          break;
      if (id == pools.size())
        pools.push_back(std::move(pool));
      MachineBasicBlock *local = lis.intervalIsInOneMBB(li);
      if (local && (vrm.hasPhys(v) || lis.isLiveInToMBB(li, local) ||
                    lis.isLiveOutOfMBB(li, local)))
        local = nullptr;
      ranges.push_back({v, &li, id, local});
    }

    std::vector<std::vector<unsigned>> unitsInPool(pools.size(),
        std::vector<unsigned>(pools.size()));
    for (unsigned a = 0; a < pools.size(); ++a) {
      for (unsigned b = 0; b < pools.size(); ++b) {
        if (a == b) {
          unitsInPool[a][b] = 1;
        } else {
          for (MCPhysReg p : pools[b].homes)
            unitsInPool[a][b] = std::max(unitsInPool[a][b],
                                         overlapCount(tri, p, pools[a]));
        }
      }
    }
    // Walk block and range extents in the same slot order. A range with a
    // liveness hole is filtered once per intersecting block, not per class.
    std::vector<const Range *> byStart, active;
    for (const Range &r : ranges) byStart.push_back(&r);
    llvm::sort(byStart, [](const Range *a, const Range *b) {
      return a->li->beginIndex() < b->li->beginIndex();
    });
    auto nextRange = byStart.begin();
    for (auto &bb : mf) {
      SlotIndex blockStart = lis.getMBBStartIdx(&bb), blockEnd = lis.getMBBEndIdx(&bb);
      active.erase(std::remove_if(active.begin(), active.end(), [&](const Range *r) {
        return r->li->endIndex() <= blockStart;
      }), active.end());
      while (nextRange != byStart.end() && (*nextRange)->li->beginIndex() < blockEnd) {
        if (blockStart < (*nextRange)->li->endIndex()) active.push_back(*nextRange);
        ++nextRange;
      }
      std::vector<const Range *> live;
      for (const Range *r : active)
        if (r->li->overlaps(blockStart, blockEnd)) live.push_back(r);
      // Preserve original register order for determinism when costs tie.
      llvm::sort(live, [](const Range *a, const Range *b) { return a->reg < b->reg; });
      std::vector<SmallVector<const Range *,8>> local(pools.size());
      bool hasLocals = false;
      for (const Range *r : live)
        if (r->local == &bb) { local[r->pool].push_back(r); hasLocals = true; }
      if (!hasLocals) continue;
      DenseMap<const MachineInstr *, unsigned> number;
      SmallVector<SlotIndex, 32> phase;
      SmallVector<const MachineInstr *, 16> instructions;
      for (const MachineInstr &mi : bb) {
        if (mi.isMetaInstruction() || mi.isInsideBundle() ||
            !lis.getSlotIndexes()->hasIndex(mi))
          continue;
        auto idx = lis.getInstructionIndex(mi);
        number[&mi] = instructions.size();
        instructions.push_back(&mi);
        phase.push_back(idx.getRegSlot(true)); // Reads and early-clobber defs.
        phase.push_back(idx.getRegSlot());     // Normal definitions.
      }
      if (phase.empty())
        continue;
      std::int64_t weight = std::clamp(
          frequencies.getBlockFreqRelativeToEntryBlock(&bb)*1024.0, 1.0, 1e7);
      for (unsigned id = 0; id < pools.size(); ++id) {
        const Pool &pool = pools[id];
        unsigned k = pool.homes.size();
        if (local[id].empty() || !k || llvm::any_of(pool.homes, [&](MCPhysReg p) {
              return overlapCount(tri, p, pool) != 1;
            }))
          continue;
        std::vector<unsigned> occupied(phase.size());
        for (unsigned i = 0; i < phase.size(); ++i) {
          const auto &mi = *instructions[i / 2];
          for (MCPhysReg p : pool.homes) {
            bool blocked = llvm::any_of(tri.regunits(p), [&](MCRegUnit u) {
              return lis.getRegUnit(u).liveAt(phase[i]);
            });
            if (!blocked) {
              for (const MachineOperand &op : mi.operands()) {
                if (op.isRegMask() && (i % 2) && op.clobbersPhysReg(p))
                  blocked = true;
                if (op.isReg() && op.getReg().isPhysical() &&
                    tri.regsOverlap(p, op.getReg()) &&
                    ((i % 2) ? op.isDef() : (op.readsReg() || op.isEarlyClobber())))
                  blocked = true;
              }
            }
            occupied[i] += blocked;
          }
        }
        // Count every live overlapping foreign range conservatively, including
        // CFG live-through values. A pair may occupy two lanes of this pool.
        // Add segment intersections by their boundary events. Avoid scanning
        // every instruction for each live range in a large basic block.
        std::vector<std::int64_t> delta(phase.size() + 1);
        for (const Range *r : live) {
          unsigned units = unitsInPool[id][r->pool];
          if (!units) continue;
          for (auto s = r->li->find(phase.front()); s != r->li->end() &&
               s->start <= phase.back(); ++s) {
            auto lo = std::lower_bound(phase.begin(), phase.end(), s->start);
            auto hi = std::lower_bound(lo, phase.end(), s->end);
            delta[lo - phase.begin()] += units;
            delta[hi - phase.begin()] -= units;
          }
        }
        std::int64_t count = 0;
        for (unsigned p = 0; p < phase.size(); ++p) {
          count += delta[p];
          occupied[p] += count;
        }
        if (*std::max_element(occupied.begin(), occupied.end()) <= k)
          continue;
        std::vector<Choice> choices;
        for (const Range *r : local[id])
          appendGaps(*r, mri, lis, tii, x86, priceReloads, weight, loadWindow,
                     sourceGapPenalty,
                     stableSource(*r->li), number, choices);
        std::vector<GapArc> arcs;
        arcs.reserve(choices.size());
        std::fill(delta.begin(), delta.end(), 0);
        for (const Choice &c : choices) {
          arcs.push_back(c.gap);
          ++delta[c.gap.begin];
          --delta[c.gap.end];
        }
        count = 0;
        for (unsigned p = 0; p < phase.size(); ++p) {
          count += delta[p];
          occupied[p] -= count;
        }
        if (priceReloads) {
          // Even after dropping all local gaps, fixed or cross-block pressure
          // can exceed capacity. Estimate its minimum stack traffic once per
          // block, rather than charging it at every instruction.
          const unsigned minimum = *std::max_element(occupied.begin(), occupied.end());
          if (minimum > k)
            SpillCost += 12 * weight * (minimum - k);
        }
        if (choices.empty())
          continue;
        GapPlan solution = solveGaps(k, occupied, arcs);
        if (!solution.feasible)
          continue;
        ++NumPlans;
        NumGaps += choices.size();
        for (unsigned i = 0; i < choices.size(); ++i)
          if (!solution.keep[i]) {
            const Choice &c = choices[i];
            rejected[vrm.getOriginal(c.reg)].push_back(c.anchors);
            if (priceReloads)
              SpillCost += c.gap.benefit;
            ++NumDropped;
          }
      }
    }
  }

  bool hasDrops(Register original) const { return rejected.count(original); }

  bool drops(Register original, SlotIndex left, SlotIndex right) const {
    auto it = rejected.find(original);
    return it != rejected.end() &&
           llvm::is_contained(it->second, Anchor{left.getBaseIndex(),
                                                 right.getBaseIndex()});
  }
};
} // namespace llvm::project_flow
#endif
