// Price the residency of loop-invariant values against spill/reload placement.
#ifndef PROJECT_FLOW_LOOP_RESIDENCY_H
#define PROJECT_FLOW_LOOP_RESIDENCY_H

#include "GapFlow.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/CalcSpillWeights.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveStacks.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/Target/TargetMachine.h"
#include <map>

namespace llvm::project_flow {

class LoopResidency {
  struct UseGroup {
    MachineInstr *reload;
    SmallVector<MachineInstr *, 4> uses;
  };

  struct Candidate {
    Register reg;
    MachineInstr *definition;
    SmallVector<UseGroup, 4> groups;
    Register sourceBase;
    MachineBasicBlock *boundaryExit = nullptr;
    bool rematerialize = false;
    bool literal = false;
    bool usesInsideLoop = false;
    std::int64_t spillCost = 0;
  };

  MachineFunction &mf;
  MachineRegisterInfo &mri;
  LiveIntervals &lis;
  VirtRegMap &vrm;
  LiveStacks &stacks;
  const MachineDominatorTree &dom;
  const MachineBlockFrequencyInfo &freq;
  const RegisterClassInfo &classes;
  VirtRegAuxInfo &weights;
  const TargetInstrInfo &tii;
  const TargetRegisterInfo &tri;
  AAResults &aa;
  bool useSourceReload;
  bool useAddressRemat;
  bool useLiteralRemat;
  bool retainReloads;
  bool deferAllHotSpills;
  bool priceOnlyAdditionalResidency;
  bool cutAtLoopBoundary;
  unsigned groupDistance;
  unsigned capacityReserve;
  unsigned reloadLead;
  bool loopOwnedResidency;

  std::int64_t executions(const MachineBasicBlock &bb) const {
    return std::clamp(freq.getBlockFreqRelativeToEntryBlock(&bb) * 1024.0,
                      1.0, 1e7);
  }

  // A direct reread is another way to evict an unchanged loaded value.
  // Restrict it to a single dominating address register and ordinary loads,
  // and prove that no instruction can clobber the source, including on a
  // subsequent loop iteration.
  Register stableSource(const MachineLoop &loop, const Candidate &choice) {
    const auto &load = *choice.definition;
    if (!useSourceReload || !load.mayLoad() || load.mayStore() ||
        !load.hasOneMemOperand() || load.hasOrderedMemoryRef() ||
        !load.getNumOperands() || !load.getOperand(0).isReg() ||
        !load.memoperands().front()->getValue() || load.hasUnmodeledSideEffects() ||
        load.getNumDefs() != 1 || load.getOperand(0).getReg() != choice.reg)
      return {};
    Register base;
    for (const auto &op : load.operands()) {
      if (op.isFI())
        return {};
      if (!op.isReg() || !op.getReg())
        continue;
      if (op.getSubReg() || op.isUndef() || (op.isDef() && op.getReg() != choice.reg))
        return {};
      if (op.isUse()) {
        if (!op.getReg().isVirtual() || (base && base != op.getReg()))
          return {};
        base = op.getReg();
      }
    }
    if (!base || base == choice.reg || !mri.hasOneDef(base) || !lis.hasInterval(base) ||
        lis.getInterval(base).hasSubRanges() || vrm.hasPhys(base))
      return {};
    // Keep the common address independent of every other loop candidate.
    for (const auto &mi : mri.reg_nodbg_instructions(base))
      if (loop.contains(mi.getParent()))
        return {};
    for (const auto &group : choice.groups) {
      if (!loop.contains(group.reload->getParent()) ||
          !dom.dominates(mri.getVRegDef(base), group.reload))
        return {};
    }
    for (const auto &bb : mf)
      for (const auto &mi : bb) {
        if (mi.isMetaInstruction() || mi.isDebugInstr())
          continue;
        if (mi.isCall() || mi.isInlineAsm() || mi.hasOrderedMemoryRef() ||
            (mi.hasUnmodeledSideEffects() && !mi.isBranch() && !mi.isReturn()) ||
            (mi.mayStore() && mi.mayAlias(&aa, load, true)))
          return {};
      }
    return base;
  }

  bool canRecreateValue(Candidate &choice) const {
    const MachineInstr &def = *choice.definition;
    if ((!useAddressRemat && !useLiteralRemat) ||
        !def.getNumExplicitOperands() || def.getNumDefs() != 1 ||
        !def.getOperand(0).isReg() || def.getOperand(0).getReg() != choice.reg ||
        def.mayLoadOrStore() || def.hasUnmodeledSideEffects() ||
        def.isNotDuplicable() || tii.isPredicated(def) ||
        !tii.isTriviallyReMaterializable(def))
      return false;
    const bool riscv = mf.getTarget().getTargetTriple().isRISCV();
    bool readsZero = false;
    bool hasSymbol = false;
    for (const auto &op : def.operands()) {
      if (op.isFI() || op.isRegMask())
        return false;
      if (op.isReg() && op.getReg()) {
        if (op.getSubReg())
          return false;
        if (op.isUse()) {
          if (!riscv || !op.getReg().isPhysical() ||
              !StringRef(tri.getName(op.getReg())).equals_insensitive("x0"))
            return false;
          readsZero = true;
        } else if (op.getReg() != choice.reg) {
          return false;
        }
      }
      hasSymbol |= op.isGlobal() || op.isSymbol() || op.isMCSymbol() ||
                   op.isBlockAddress();
    }
    // RISC-V materializes an integer constant with a bare `lui rd, imm20`,
    // which the target reports as cheap as a move but which reads no zero
    // register, so the zero-read test below misses it. Such a constant is a
    // literal: recreate it at each reload group instead of growing the frame
    // and reloading it from a slot inside the loop.
    choice.literal = !hasSymbol && useLiteralRemat &&
        (def.isMoveImmediate() || (readsZero && tii.isAsCheapAsAMove(def)) ||
         (riscv && !readsZero && tii.isAsCheapAsAMove(def)));
    return (hasSymbol && useAddressRemat) || choice.literal;
  }

  std::int64_t addressInstructionCost(const MachineInstr &mi) const {
    const auto bytes = tii.getInstSizeInBytes(mi);
    return bytes ? llvm::divideCeil(bytes, 4) : 2;
  }

  MachineBasicBlock *findBoundaryExit(const MachineLoop &loop,
                                     const Candidate &choice) const {
    if (!cutAtLoopBoundary || choice.usesInsideLoop ||
        loop.contains(choice.definition->getParent()))
      return nullptr;
    auto *exit = loop.getUniqueExitBlock();
    if (!exit || exit->isEHPad() ||
        llvm::any_of(exit->predecessors(), [&](auto *pred) { return !loop.contains(pred); }))
      return nullptr;
    const auto *defBlock = choice.definition->getParent();
    SmallPtrSet<const MachineBasicBlock *, 32> reachable;
    SmallVector<const MachineBasicBlock *, 16> pending{exit};
    while (!pending.empty()) {
      const auto *block = pending.pop_back_val();
      if (block == defBlock || !reachable.insert(block).second)
        continue;
      if (reachable.size() > 512)
        return nullptr;
      pending.append(block->succ_begin(), block->succ_end());
    }
    bool after = false;
    for (const auto &group : choice.groups) {
      const auto *block = group.reload->getParent();
      if (!reachable.contains(block))
        continue;
      if (!dom.dominates(exit, block))
        return nullptr;
      after = true;
    }
    return after ? exit : nullptr;
  }

  std::int64_t boundaryCost(const MachineLoop &loop, Candidate &choice) {
    const auto restored = executions(*choice.boundaryExit);
    const auto stack = executions(*loop.getLoopPreheader()) + 2 * restored;
    if (!canRecreateValue(choice))
      return stack;
    stats.addressEdges += !choice.literal;
    const auto remat = addressInstructionCost(*choice.definition) * restored;
    choice.rematerialize = remat < stack;
    stats.cheaperAddressEdges += choice.rematerialize && !choice.literal;
    return choice.rematerialize ? remat : stack;
  }

  std::int64_t recoveryCost(Candidate &choice) {
    const auto defFrequency = executions(*choice.definition->getParent());
    const auto stackCost = choice.spillCost -
                           (choice.sourceBase ? defFrequency : 0);
    if (!canRecreateValue(choice))
      return stackCost;

    stats.addressEdges += !choice.literal;
    // Same reload windows and destination register demand as the stack
    // route. Contract the parallel recovery edges to their cheaper cost.
    // With Thumb, four bytes cover one instruction and a wide address pseudo
    // can expand into two or more instructions.
    std::int64_t rematFrequency = 0;
    for (const auto &group : choice.groups)
      rematFrequency += executions(*group.reload->getParent());
    // The original address definition is removed when the value is recreated.
    const auto addressCost = addressInstructionCost(*choice.definition) *
        std::max<std::int64_t>(0, rematFrequency - defFrequency);
    choice.rematerialize = addressCost < stackCost;
    stats.cheaperAddressEdges += choice.rematerialize && !choice.literal;
    return choice.rematerialize ? addressCost : stackCost;
  }

  GapPlan chooseLoopResidence(unsigned capacity, std::vector<unsigned> occupied,
                              ArrayRef<BitVector> useWindows,
                              ArrayRef<GapArc> wholeLoop) {
    std::vector<GapArc> gaps;
    SmallVector<unsigned, 16> candidateStarts;
    for (unsigned i = 0; i < wholeLoop.size(); ++i) {
      candidateStarts.push_back(gaps.size());
      const auto &windows = useWindows[i];
      const unsigned stop = windows.size();
      auto start = windows.find_first_unset();
      while (start >= 0) {
        const auto nextUse = windows.find_first_in(start, stop);
        const unsigned end = nextUse < 0 ? stop : unsigned(nextUse);
        gaps.push_back({unsigned(start), end, 0});
        start = windows.find_first_unset_in(end, stop);
      }
      const unsigned count = gaps.size() - candidateStarts.back();
      if (count)
        for (auto &gap : MutableArrayRef<GapArc>(gaps).take_back(count))
          gap.benefit = std::max<std::int64_t>(1, wholeLoop[i].benefit / count);
    }
    candidateStarts.push_back(gaps.size());
    const auto partial = solveGaps(capacity, occupied, gaps);
    GapPlan result{partial.feasible, std::vector<bool>(wholeLoop.size()), 0};
    if (!partial.feasible)
      return result;

    // A whole-loop resident needs all its gaps. Give up incomplete routes
    // before testing which remaining values fit in the released capacity.
    auto reserve = [&](unsigned i) {
      for (unsigned j = candidateStarts[i]; j < candidateStarts[i + 1]; ++j)
        for (unsigned phase = gaps[j].begin; phase < gaps[j].end; ++phase)
          ++occupied[phase];
      result.keep[i] = true;
      result.savedCost += wholeLoop[i].benefit;
    };
    SmallVector<unsigned, 16> unplaced;
    for (unsigned i = 0; i < wholeLoop.size(); ++i) {
      bool complete = true;
      for (unsigned j = candidateStarts[i]; j < candidateStarts[i + 1]; ++j)
        complete &= partial.keep[j];
      if (complete)
        reserve(i);
      else
        unplaced.push_back(i);
    }
    llvm::stable_sort(unplaced, [&](unsigned a, unsigned b) {
      return wholeLoop[a].benefit > wholeLoop[b].benefit;
    });
    for (unsigned i : unplaced) {
      bool fits = true;
      for (unsigned j = candidateStarts[i]; fits && j < candidateStarts[i + 1]; ++j)
        for (unsigned phase = gaps[j].begin; phase < gaps[j].end; ++phase)
          if (occupied[phase] >= capacity) {
            fits = false;
            break;
          }
      if (fits)
        reserve(i);
    }
    return result;
  }

  // With the full-loop decisions fixed, spend the available slots on keeping
  // already restored values through gaps. Each selected arc removes one
  // restoration without changing the original instruction or use order.
  void shareRestorations(unsigned capacity, std::vector<unsigned> occupied,
                         const DenseMap<const MachineInstr *, unsigned> &phaseOf,
                         std::vector<Candidate> &candidates,
                         const std::vector<bool> &evicted) {
    struct Gap {
      unsigned candidate;
      unsigned group;
    };
    std::vector<GapArc> arcs;
    std::vector<Gap> gaps;
    std::vector<std::vector<bool>> join(candidates.size());
    for (unsigned i = 0; i < candidates.size(); ++i) {
      if (!evicted[i]) {
        for (unsigned &demand : occupied)
          ++demand;
        continue;
      }
      const auto &choice = candidates[i];
      join[i].resize(choice.groups.size());
      for (unsigned j = 0; j < choice.groups.size(); ++j) {
        const auto &group = choice.groups[j];
        auto first = phaseOf.find(group.reload);
        auto last = phaseOf.find(group.uses.back());
        if (first == phaseOf.end() || last == phaseOf.end())
          continue;
        for (unsigned p = first->second; p <= last->second; ++p)
          ++occupied[p];
        if (!j || choice.groups[j - 1].reload->getParent() != group.reload->getParent())
          continue;
        const unsigned start = phaseOf.lookup(choice.groups[j - 1].uses.back()) + 1;
        if (start >= first->second) {
          join[i][j] = true;
          continue;
        }
        const auto cost = choice.rematerialize ? addressInstructionCost(*choice.definition) : 2;
        arcs.push_back({start, first->second, cost * executions(*group.reload->getParent())});
        gaps.push_back({i, j});
      }
    }
    if (!arcs.empty()) {
      const auto plan = solveGaps(capacity, occupied, arcs);
      if (plan.feasible)
        for (unsigned i = 0; i < gaps.size(); ++i)
          if (plan.keep[i])
            join[gaps[i].candidate][gaps[i].group] = true;
    }
    for (unsigned i = 0; i < candidates.size(); ++i) {
      if (!evicted[i] || llvm::none_of(join[i], [](bool yes) { return yes; }))
        continue;
      auto &groups = candidates[i].groups;
      SmallVector<UseGroup, 4> merged;
      for (unsigned j = 0; j < groups.size(); ++j) {
        if (join[i][j]) {
          merged.back().uses.append(groups[j].uses.begin(), groups[j].uses.end());
          ++stats.sharedRestorations;
        } else {
          merged.push_back(std::move(groups[j]));
        }
      }
      groups = std::move(merged);
    }
  }

  // A store in the value's defining block is executed once along each
  // path that reaches its uses. Each group costs a separate reload, charged
  // at the frequency of its placement. A value spanning an unused loop
  // therefore has only boundary costs.
  bool collect(const MachineLoop &loop, Register reg, Candidate &candidate) {
    if (mri.reg_empty(reg) || !mri.hasOneDef(reg) || !lis.hasInterval(reg) ||
        vrm.hasPhys(reg) || vrm.getOriginal(reg) != reg)
      return false;
    const auto &li = lis.getInterval(reg);
    if (li.empty() || li.hasSubRanges() || !li.isSpillable())
      return false;
    auto *preheader = loop.getLoopPreheader();
    auto *definition = mri.getVRegDef(reg);
    // A value defined inside the loop is carried around the backedge. Its
    // store is executed once per iteration instead of once per loop entry,
    // which the spill cost below already reflects, so it takes part in the
    // same residency decision as an invariant. Only the boundary-exit route
    // is unavailable to it.
    if (!preheader || !definition || definition->getParent()->isEHPad() ||
        (!loopOwnedResidency && loop.contains(definition->getParent())) ||
        (!loopOwnedResidency &&
         !dom.dominates(definition->getParent(), preheader)) ||
        (!loopOwnedResidency && !lis.isLiveInToMBB(li, loop.getHeader())) ||
        definition->isTerminator() || definition->isBundled() ||
        definition->isPHI() || definition->isInlineAsm() ||
        !lis.getSlotIndexes()->hasIndex(*definition))
      return false;

    SmallVector<MachineInstr *, 8> uses;
    for (const auto &op : mri.reg_operands(reg)) {
      if (op.isDebug() || op.isUndef() || op.getSubReg() || op.isTied())
        return false;
      if (!op.isUse())
        continue;
      auto *use = const_cast<MachineInstr *>(op.getParent());
      if (use->isPHI() || use->isBundled() || use->isTerminator() ||
          use->getParent()->isEHPad() ||
          use->isInlineAsm() || use->isMetaInstruction() ||
          !lis.getSlotIndexes()->hasIndex(*use) ||
          (!loopOwnedResidency && !dom.dominates(definition, use)) ||
          (loopOwnedResidency && !loop.contains(use->getParent()) &&
           !dom.dominates(definition, use)))
        return false;
      uses.push_back(use);
    }
    if (uses.empty())
      return false;
    llvm::sort(uses, [&](const auto *a, const auto *b) {
      return lis.getInstructionIndex(*a) < lis.getInstructionIndex(*b);
    });
    uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
    candidate.reg = reg;
    candidate.definition = definition;
    candidate.usesInsideLoop = loopOwnedResidency &&
        loop.contains(definition->getParent());
    // A loop-invariant store is executed once per loop entry, so every use
    // group is a separate reload. A value defined inside the loop already
    // stores on every iteration wherever its definition lands; keeping it
    // resident does not remove that store, only the ones the residency plan
    // would otherwise place around the region. Price it by the saved copy
    // traffic instead of by its raw access count.
    const bool loopOwned =
        loopOwnedResidency && loop.contains(definition->getParent());
    // A value carried around the backedge is stored and reloaded once per
    // iteration whatever the plan decides, so its keep benefit is the copy
    // this region would add on top of that: one extra reload per group and a
    // store between them. It is not its raw access count, which made the
    // candidate look free to keep and evicted the genuinely local values.
    candidate.spillCost = loopOwned ? 0 : executions(*definition->getParent());
    MachineInstr *first = nullptr;
    for (auto *use : uses) {
      auto &bb = *use->getParent();
      candidate.usesInsideLoop |= loop.contains(&bb);
      // A restoration outside the loop can serve a complete block. Inside
      // the loop, bound the length of the temporary competing for registers.
      if (!first || first->getParent() != &bb ||
          (loop.contains(&bb) &&
           lis.getInstructionIndex(*first).getApproxInstrDistance(
               lis.getInstructionIndex(*use)) > groupDistance)) {
        first = use;
        MachineInstr *reload = use;
        if (loop.contains(&bb)) {
          auto where = use->getIterator();
          for (unsigned advance = 0; advance < reloadLead && where != bb.begin();) {
            --where;
            if (where->isCall() || where->isInlineAsm() || where->isPHI() ||
                where->isTerminator() || where->isBundled() || where->isCFIInstruction())
              break;
            if (!lis.getSlotIndexes()->hasIndex(*where))
              continue;
            reload = &*where;
            ++advance;
          }
        }
        candidate.groups.push_back({reload, {}});
        if (loopOwned)
          candidate.spillCost += (candidate.groups.size() == 1 ? 0 : 1) * executions(bb);
        else
          candidate.spillCost += 2 * executions(bb);
      }
      candidate.groups.back().uses.push_back(use);
    }
    return true;
  }

  unsigned overlap(ArrayRef<MCPhysReg> pool, const TargetRegisterClass *rc) {
    unsigned count = 0;
    for (MCPhysReg candidate : classes.getOrder(rc)) {
      unsigned aliases = llvm::count_if(pool, [&](MCPhysReg p) {
        return tri.regsOverlap(p, candidate);
      });
      count = std::max(count, aliases);
    }
    return count;
  }

  // The original definition and bypass uses retain the original virtual
  // register. The exit value serves only users dominated by the restore.
  void spillAtBoundary(const MachineLoop &loop, const Candidate &choice) {
    const Register reg = choice.reg;
    const auto *rc = mri.getRegClass(reg);
    auto &exit = *choice.boundaryExit;
    auto &preheader = *loop.getLoopPreheader();
    mri.clearKillFlags(reg);
    const Register restored = mri.createVirtualRegister(rc);
    vrm.grow();
    {
      auto before = exit.SkipPHIsAndLabels(exit.begin());
      auto predecessor = before == exit.begin() ? exit.end() : std::prev(before);
      if (choice.rematerialize) {
        tii.reMaterialize(exit, before, restored, 0, *choice.definition);
        stats.addressValues += !choice.literal;
        stats.addressMaterializations += !choice.literal;
        stats.literalMaterializations += choice.literal;
      } else {
        auto &frame = mf.getFrameInfo();
        Align align = tri.getSpillAlign(*rc);
        if (!tri.canRealignStack(mf))
          align = std::min(align, mf.getSubtarget().getFrameLowering()->getStackAlign());
        const int slot = frame.CreateSpillStackObject(tri.getSpillSize(*rc), align);
        auto store = preheader.getFirstTerminator();
        auto earlier = store == preheader.begin() ? preheader.end() : std::prev(store);
        tii.storeRegToStackSlot(preheader, store, reg, false, slot, rc, Register());
        lis.InsertMachineInstrRangeInMaps(
            earlier == preheader.end() ? preheader.begin() : std::next(earlier), store);
        tii.loadRegFromStackSlot(exit, before, restored, slot, rc, Register());
        auto &range = stacks.getOrCreateInterval(slot, rc);
        range.addSegment({lis.getSlotIndexes()->getZeroIndex(),
                          lis.getSlotIndexes()->getLastIndex(),
                          range.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
      }
      lis.InsertMachineInstrRangeInMaps(
          predecessor == exit.end() ? exit.begin() : std::next(predecessor), before);
      for (const auto &group : choice.groups) {
        if (!dom.dominates(&exit, group.reload->getParent()))
          continue;
        for (auto *use : group.uses)
          for (auto &op : use->operands())
            if (op.isReg() && op.isUse() && op.getReg() == reg)
              op.setReg(restored);
      }
    }
    lis.removeInterval(reg);
    weights.calculateSpillWeightAndHint(lis.createAndComputeVirtRegInterval(reg));
    weights.calculateSpillWeightAndHint(lis.createAndComputeVirtRegInterval(restored));
    ++stats.spilled;
    ++stats.boundaryValues;
    ++stats.boundaryCuts;
    ++stats.reloadGroups;
  }

  void spill(const Candidate &choice, DenseSet<Register> &extendedAddresses) {
    const Register reg = choice.reg;
    const auto *rc = mri.getRegClass(reg);
    auto &frame = mf.getFrameInfo();
    Align align = tri.getSpillAlign(*rc);
    const auto *lowering = mf.getSubtarget().getFrameLowering();
    if (!tri.canRealignStack(mf))
      align = std::min(align, lowering->getStackAlign());
    auto *def = choice.definition;
    const int slot = choice.sourceBase || choice.rematerialize
        ? -1 : frame.CreateSpillStackObject(tri.getSpillSize(*rc), align);
    mri.clearKillFlags(reg);
    if (slot >= 0) {
      auto &defBlock = *def->getParent();
      auto after = std::next(def->getIterator());
      tii.storeRegToStackSlot(defBlock, after, reg, true, slot, rc, Register());
      lis.InsertMachineInstrRangeInMaps(std::next(def->getIterator()), after);
      for (auto &op : def->operands())
        if (op.isReg() && op.isDef() && op.getReg() == reg)
          op.setIsDead(false);
    }
    for (const auto &group : choice.groups) {
      // A manually restored value has its own definition and interval. The
      // original interval ends at the explicit spill or is removed below.
      // InlineSpiller cannot use that interval as the origin of later spills.
      const Register piece = mri.cloneVirtualRegister(reg);
      vrm.grow();
      auto &bb = *group.reload->getParent();
      auto before = group.reload->getIterator();
      auto predecessor = before == bb.begin() ? bb.end() : std::prev(before);
      if (choice.rematerialize) {
        tii.reMaterialize(bb, before, piece, 0, *def);
      } else if (choice.sourceBase) {
        auto *load = mf.CloneMachineInstr(def);
        load->getOperand(0).setReg(piece);
        load->getOperand(0).setIsDead(false);
        for (auto &op : load->operands())
          if (op.isReg() && op.isUse())
            op.setIsKill(false);
        bb.insert(before, load);
      } else {
        tii.loadRegFromStackSlot(bb, before, piece, slot, rc, Register());
      }
      lis.InsertMachineInstrRangeInMaps(
          predecessor == bb.end() ? bb.begin() : std::next(predecessor), before);
      for (auto *use : group.uses)
        for (auto &op : use->operands())
          if (op.isReg() && op.isUse() && op.getReg() == reg) {
            op.setReg(piece);
            op.setIsKill(false);
          }
      mri.recomputeRegClass(piece);
      weights.calculateSpillWeightAndHint(lis.createAndComputeVirtRegInterval(piece));
    }
    lis.removeInterval(reg);
    if (slot < 0) {
      lis.RemoveMachineInstrFromMaps(*def);
      def->eraseFromParent();
      if (choice.rematerialize) {
        stats.addressValues += !choice.literal;
        if (choice.literal)
          stats.literalMaterializations += choice.groups.size();
        else
          stats.addressMaterializations += choice.groups.size();
      } else {
        extendedAddresses.insert(choice.sourceBase);
        ++stats.sourceReloads;
      }
    } else {
      weights.calculateSpillWeightAndHint(lis.createAndComputeVirtRegInterval(reg));

      // A stack slot survives repeated backedges. Reserve it through the
      // function until a CFG-aware stack-liveness pass can shorten it.
      auto &range = stacks.getOrCreateInterval(slot, rc);
      range.addSegment({lis.getSlotIndexes()->getZeroIndex(),
                        lis.getSlotIndexes()->getLastIndex(),
                        range.getNextValue(SlotIndex(), stacks.getVNInfoAllocator())});
    }
    ++stats.spilled;
    stats.reloadGroups += choice.groups.size();
    stats.boundaryValues += !choice.usesInsideLoop;
  }

  void solve(const MachineLoop &loop, ArrayRef<MCPhysReg> pool,
             std::vector<Candidate> &candidates) {
    if (candidates.empty() || pool.size() <= capacityReserve)
      return;
    // Model each read phase and definition phase in every loop block.
    SmallVector<SlotIndex, 128> phases;
    SmallVector<const MachineInstr *, 64> instructions;
    DenseMap<const MachineInstr *, unsigned> phaseOf;
    SmallVector<const MachineBasicBlock *, 8> blocks(loop.block_begin(), loop.block_end());
    llvm::sort(blocks, [&](const MachineBasicBlock *a, const MachineBasicBlock *b) {
      return lis.getMBBStartIdx(a) < lis.getMBBStartIdx(b);
    });
    for (const auto *bb : blocks)
      for (const auto &mi : *bb) {
        if (!lis.getSlotIndexes()->hasIndex(mi))
          continue;
        const auto index = lis.getInstructionIndex(mi);
        phaseOf[&mi] = phases.size();
        instructions.push_back(&mi);
        phases.push_back(index.getRegSlot(true));
        phases.push_back(index.getRegSlot());
      }
    if (phases.empty())
      return;

    DenseSet<Register> optional;
    for (const auto &choice : candidates)
      optional.insert(choice.reg);
    std::vector<std::int64_t> delta(phases.size() + 1);
    DenseMap<const TargetRegisterClass *, unsigned> registerOverlap;
    for (unsigned r = 0; r < mri.getNumVirtRegs(); ++r) {
      Register reg = Register::index2VirtReg(r);
      if (optional.contains(reg) || !lis.hasInterval(reg) || mri.reg_nodbg_empty(reg))
        continue;
      const auto &li = lis.getInterval(reg);
      auto [entry, fresh] = registerOverlap.try_emplace(mri.getRegClass(reg), 0);
      if (fresh)
        entry->second = overlap(pool, entry->first);
      if (!entry->second)
        continue;
      for (auto segment = li.find(phases.front()); segment != li.end() &&
           segment->start <= phases.back(); ++segment) {
        const auto begin = std::lower_bound(phases.begin(), phases.end(), segment->start);
        const auto end = std::lower_bound(begin, phases.end(), segment->end);
        delta[begin - phases.begin()] += entry->second;
        delta[end - phases.begin()] -= entry->second;
      }
    }
    std::vector<unsigned> occupied(phases.size());
    std::int64_t active = 0;
    unsigned peakWithoutCalls = 0;
    for (unsigned i = 0; i < phases.size(); ++i) {
      active += delta[i];
      unsigned ordinary = active;
      unsigned clobbered = 0;
      const auto &instruction = *instructions[i / 2];
      for (MCPhysReg p : pool) {
        bool blocked = llvm::any_of(tri.regunits(p), [&](MCRegUnit unit) {
          return lis.getRegUnit(unit).liveAt(phases[i]);
        });
        if (!blocked)
          blocked = llvm::any_of(instruction.operands(), [&](const MachineOperand &op) {
            return op.isReg() && op.getReg().isPhysical() &&
                   tri.regsOverlap(p, op.getReg()) &&
                   (i % 2 ? op.isDef() : op.readsReg() || op.isEarlyClobber());
          });
        ordinary += blocked;
        if (!blocked && i % 2)
          clobbered += llvm::any_of(instruction.operands(), [&](const MachineOperand &op) {
            return op.isRegMask() && op.clobbersPhysReg(p);
          });
      }
      peakWithoutCalls = std::max(peakWithoutCalls, ordinary);
      occupied[i] = ordinary + clobbered;
    }
    const unsigned capacity = pool.size() - capacityReserve;
    // Pressure caused only by calls can be solved by a short spill around
    // each call. This model offers whole-loop eviction, so leave those cases
    // to the placement stage. Charge call clobbers in all plans it does solve.
    if (peakWithoutCalls + candidates.size() <= capacity)
      return;

    DenseSet<Register> sourceBases;
    for (auto &choice : candidates) {
      choice.boundaryExit = findBoundaryExit(loop, choice);
      if (!choice.boundaryExit)
        choice.sourceBase = stableSource(loop, choice);
      if (choice.sourceBase)
        sourceBases.insert(choice.sourceBase);
    }
    // A source reread can extend its address across the whole loop.
    for (Register base : sourceBases) {
      const auto count = overlap(pool, mri.getRegClass(base));
      auto &li = lis.getInterval(base);
      for (unsigned i = 0; i < phases.size(); ++i)
        if (!li.liveAt(phases[i]))
          occupied[i] += count;
    }

    std::vector<unsigned> fixed = retainReloads ? occupied : std::vector<unsigned>();

    // Both routes need one register in each reload/use window. A resident
    // needs extra capacity only between those windows.
    SmallVector<BitVector, 16> useWindows;
    for (const auto &choice : candidates) {
      if (priceOnlyAdditionalResidency)
        useWindows.emplace_back(phases.size());
      for (const auto &group : choice.groups) {
        auto first = phaseOf.find(group.reload);
        auto last = phaseOf.find(group.uses.back());
        if (first == phaseOf.end() || last == phaseOf.end())
          continue;
        if (priceOnlyAdditionalResidency)
          useWindows.back().set(first->second, last->second + 1);
        else
          for (unsigned p = first->second; p <= last->second; ++p)
            ++occupied[p];
      }
      if (priceOnlyAdditionalResidency)
        for (unsigned phase : useWindows.back().set_bits())
          ++occupied[phase];
    }

    std::vector<GapArc> arcs;
    arcs.reserve(candidates.size());
    const auto count = static_cast<std::int64_t>(candidates.size());
    const std::int64_t scale = 1 + count * count;
    for (unsigned i = 0; i < candidates.size(); ++i) {
      auto &choice = candidates[i];
      const std::int64_t cost = choice.boundaryExit ? boundaryCost(loop, choice)
                                                   : recoveryCost(choice);
      if (cost > (std::numeric_limits<std::int64_t>::max() / 8 - i) / scale)
        return;
      arcs.push_back({0, unsigned(phases.size()), scale * cost + i});
    }
    ++stats.regions;
    stats.candidates += arcs.size();
    const auto solution = priceOnlyAdditionalResidency
        ? chooseLoopResidence(capacity, std::move(occupied), useWindows, arcs)
        : solveGaps(capacity, occupied, arcs);
    if (!solution.feasible) {
      ++stats.infeasible;
      return;
    }
    const bool deferHot = deferAllHotSpills &&
        llvm::none_of(solution.keep, [](bool keep) { return keep; });
    std::vector<bool> evicted(candidates.size());
    for (unsigned i = 0; i < candidates.size(); ++i) {
      const auto &choice = candidates[i];
      evicted[i] = !solution.keep[i] && (!deferHot || !choice.usesInsideLoop);
      stats.deferredAddresses += choice.rematerialize && !choice.literal &&
                                !solution.keep[i] && !evicted[i];
    }
    if (retainReloads && llvm::any_of(evicted, [](bool yes) { return yes; }))
      shareRestorations(capacity, std::move(fixed), phaseOf, candidates, evicted);
    DenseSet<Register> extendedAddresses;
    for (unsigned i = 0; i < candidates.size(); ++i)
      if (evicted[i]) {
        if (candidates[i].boundaryExit)
          spillAtBoundary(loop, candidates[i]);
        else
          spill(candidates[i], extendedAddresses);
      }
    for (Register base : extendedAddresses) {
      mri.clearKillFlags(base);
      lis.removeInterval(base);
      weights.calculateSpillWeightAndHint(lis.createAndComputeVirtRegInterval(base));
    }
  }

  void visit(const MachineLoop &loop) {
    for (const auto *subloop : loop)
      visit(*subloop);
    // Group candidates by their actual ordered pool. A narrower class is
    // handled separately, including the alias pressure of wider classes.
    std::map<std::vector<MCPhysReg>, std::vector<Candidate>> byPool;
    for (unsigned i = 0; i < mri.getNumVirtRegs(); ++i) {
      const Register reg = Register::index2VirtReg(i);
      Candidate candidate;
      if (!collect(loop, reg, candidate))
        continue;
      auto pool = classes.getOrder(mri.getRegClass(reg));
      if (pool.empty() || llvm::any_of(pool, [&](MCPhysReg p) {
            return llvm::count_if(pool, [&](MCPhysReg q) {
              return tri.regsOverlap(p, q);
            }) != 1;
          }))
        continue;
      byPool[{pool.begin(), pool.end()}].push_back(std::move(candidate));
    }
    // A prior pool may rewrite instructions but does not erase uses.
    for (auto &[pool, candidates] : byPool)
      solve(loop, pool, candidates);
  }

public:
  struct Stats {
    unsigned regions = 0, candidates = 0, spilled = 0;
    unsigned infeasible = 0, reloadGroups = 0, sourceReloads = 0, boundaryValues = 0;
    unsigned boundaryCuts = 0;
    unsigned literalMaterializations = 0;
    unsigned addressEdges = 0, addressValues = 0, addressMaterializations = 0;
    unsigned cheaperAddressEdges = 0, deferredAddresses = 0, sharedRestorations = 0;
  };

private:
  Stats stats;

public:
  LoopResidency(MachineFunction &mf, LiveIntervals &lis, VirtRegMap &vrm,
                LiveStacks &stacks, const MachineDominatorTree &dom,
                const MachineBlockFrequencyInfo &freq,
                const RegisterClassInfo &classes, VirtRegAuxInfo &weights,
                AAResults &aa, bool useSourceReload, bool useAddressRemat,
                bool useLiteralRemat, bool retainReloads,
                bool deferAllHotSpills, bool priceOnlyAdditionalResidency,
                bool cutAtLoopBoundary, unsigned groupDistance,
                unsigned capacityReserve, unsigned reloadLead,
                bool loopOwnedResidency)
      : mf(mf), mri(mf.getRegInfo()), lis(lis), vrm(vrm), stacks(stacks), dom(dom),
        freq(freq), classes(classes), weights(weights),
        tii(*mf.getSubtarget().getInstrInfo()), tri(*mf.getSubtarget().getRegisterInfo()),
        aa(aa), useSourceReload(useSourceReload), useAddressRemat(useAddressRemat),
        useLiteralRemat(useLiteralRemat),
        retainReloads(retainReloads),
        deferAllHotSpills(deferAllHotSpills),
        priceOnlyAdditionalResidency(priceOnlyAdditionalResidency && retainReloads),
        cutAtLoopBoundary(cutAtLoopBoundary),
        groupDistance(groupDistance),
        capacityReserve(capacityReserve), reloadLead(reloadLead),
        loopOwnedResidency(loopOwnedResidency) {}

  Stats run(const MachineLoopInfo &loops) {
    // Every function, not just ones without debug info. The original guard
    // skipped the entire feature whenever a !DISubprogram was attached, which
    // is also where Thumb's MIR keeps it, so Cortex-M33 measured zero
    // loop-residency candidates on all 78 BEEBS programs while RISC-V found
    // 1,433 on the same corpus.
    for (const auto *loop : loops)
      visit(*loop);
    return stats;
  }
};

} // namespace llvm::project_flow
#endif
