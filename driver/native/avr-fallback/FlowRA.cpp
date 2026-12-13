// Target-independent LLVM 24.0.0git register allocator.
// LLVM owns target constraints, live ranges, spill insertion and final
// rewriting.
#include "AllocationHints.h"
#include "llvm19/RegAllocBase.h"
#include "BlockGapPlan.h"
#include "LoopEdgeCosts.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/CalcSpillWeights.h"
#include "llvm/CodeGen/LiveDebugVariables.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveRangeEdit.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/LiveStacks.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/RegAllocRegistry.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/Spiller.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <queue>
#include <tuple>
#include <vector>

using namespace llvm;

namespace {
cl::opt<std::string> ReportPath("flow-ra-report", cl::Hidden, cl::init(""));

cl::opt<bool> CommitGaps(
    "flow-ra-commit-gaps", cl::Hidden, cl::init(false),
    cl::desc("Realize the block flow plan before assigning its original intervals"));

cl::opt<bool> RepairPressure(
    "flow-ra-repair", cl::Hidden, cl::init(false),
    cl::desc("Try recoloring crowded live ranges"));

cl::opt<bool> UseStableLoads(
    "flow-ra-stable-load", cl::Hidden, cl::init(false),
    cl::desc("Reuse a proven unchanged source location after eviction"));

cl::opt<bool>
    UseCopyCost("flow-ra-copy-cost", cl::Hidden, cl::init(false),
                cl::desc("Price copy affinity and first-use callee saves"));

cl::opt<bool> LocalOrder("flow-ra-local-order", cl::Hidden, cl::init(false),
                         cl::desc("Color local intervals in instruction order when register pressure permits"));

struct Candidate {
  const LiveInterval *range;
  double benefit;
};

struct QueueEntry {
  bool required, anchored, planned;
  float weight;
  unsigned reg;
  const LiveInterval *range;
  bool operator<(const QueueEntry &other) const {
    return std::tie(required, anchored, planned, weight, reg) <
           std::tie(other.required, other.anchored, other.planned, other.weight,
                    other.reg);
  }
};

class FlowRA final : public MachineFunctionPass,
                     private RegAllocBase,
                     private LiveRangeEdit::Delegate {
  MachineFunction *function = nullptr;
  MachineBlockFrequencyInfo *frequencies = nullptr;
  std::unique_ptr<Spiller> writer;
  VirtRegAuxInfo *weights = nullptr;
  std::priority_queue<QueueEntry> pending;
  DenseMap<Register, MCRegister> preferred;
  project_flow::BlockGapPlan gapPlan;
  project_flow::LoopEdgeCosts loopEdges;
  const BitVector *bannedLocations = nullptr;
  // During a shrink-wrapping trial, only block-local values may use a
  // preserved register. Rollback restores the original legal assignment.
  const MachineBasicBlock *saveRegion = nullptr;
  SmallVector<const MachineBasicBlock *, 32> localBlock;
  bool permitsLocation(Register v, MCRegister p) const {
    return (!bannedLocations || !bannedLocations->test(p)) &&
           (!saveRegion || !(*RegClassInfo).getLastCalleeSavedAlias(p) ||
            localBlock[v.virtRegIndex()] == saveRegion);
  }

  unsigned accepted = 0, gapSplits = 0, stableLoads = 0;

  // For one physical register, consecutive time positions have zero-cost arcs.
  // An interval adds an arc (start, end) with cost -benefit. A single cheapest
  // path picks compatible intervals. This is the compressed DAG recurrence.
  // Each successive register plans the unclaimed intervals of its class.
  void planClass(std::vector<Candidate> &group, const TargetRegisterClass *rc) {
    std::sort(group.begin(), group.end(), [](const auto &a, const auto &b) {
      if (a.range->endIndex() != b.range->endIndex())
        return a.range->endIndex() < b.range->endIndex();
      return a.range->reg() < b.range->reg();
    });
    for (MCRegister physical : (*RegClassInfo).getOrder(rc)) {
      if (group.empty())
        break;
      std::vector<SlotIndex> ends;
      std::vector<double> best(1, 0);
      std::vector<size_t> parent(1, 0);
      std::vector<bool> take(1, false);
      for (const Candidate &c : group) {
        size_t previous =
            std::upper_bound(ends.begin(), ends.end(), c.range->beginIndex()) -
            ends.begin();
        double through = best[previous] + c.benefit +
                         loopGain(c.range->reg(), physical);
        bool use = through > best.back() &&
                   Matrix->checkInterference(*c.range, physical) ==
                       LiveRegMatrix::IK_Free;
        parent.push_back(use ? previous : ends.size());
        best.push_back(use ? through : best.back());
        take.push_back(use);
        ends.push_back(c.range->endIndex());
      }
      for (size_t i = group.size(); i; i = parent[i])
        if (take[i])
          preferred[group[i - 1].range->reg()] = physical;
      group.erase(std::remove_if(group.begin(), group.end(),
                                 [&](const auto &c) {
                                   return preferred.count(c.range->reg());
                                 }),
                  group.end());
    }
  }

  // LLVM's weight is an access density with adjustments for hints and
  // rematerialization. Evicting a whole interval incurs its total cost.
  double spillCost(const LiveInterval &li) const {
    if (!li.isSpillable())
      return std::numeric_limits<double>::infinity();
    return double(li.weight()) / normalizeSpillWeight(1.0f, li.getSize(), 0);
  }

  void enqueueImpl(const LiveInterval *li) override {
    if (LocalOrder) {
      auto *rc = MRI->getRegClass(li->reg());
      bool global = rc->GlobalPriority ||
                    li->getSize() / SlotIndex::InstrDist > 2 * (*RegClassInfo).getNumAllocatableRegs(rc) ||
                    !LIS->intervalIsInOneMBB(*li);
      const unsigned order = global ? li->getSize() :
          li->beginIndex().getApproxInstrDistance(LIS->getSlotIndexes()->getLastIndex());
      pending.push({VRM->hasKnownPreference(li->reg()), global, false,
                    static_cast<float>(order), ~li->reg().id(), li});
      return;
    }
    pending.push({!li->isSpillable(),
                  UseCopyCost && MRI->getSimpleHint(li->reg()).isPhysical(),
                  bool(preferred.count(li->reg())), li->weight(),
                  li->reg().id(), li});
  }
  const LiveInterval *dequeue() override {
    if (pending.empty())
      return nullptr;
    auto *li = pending.top().range;
    pending.pop();
    return li;
  }
  Spiller &spiller() override { return *writer; }

  // The existing split edit can replace one instruction. Let InlineSpiller
  // handle target folds that need an additional register transfer.
  template <typename Address>
  MachineInstr *foldSingleInstruction(const TargetInstrInfo &tii,
                                     MachineInstr &instruction,
                                     ArrayRef<unsigned> operands,
                                     Address &&address) {
    MachineInstr *copy = nullptr;
    auto *folded = tii.foldMemoryOperand(instruction, operands, address, copy, LIS);
    if (!copy)
      return folded;
    if (folded)
      folded->eraseFromParent();
    copy->eraseFromParent();
    return nullptr;
  }


  bool LRE_CanEraseVirtReg(Register v) override {
    auto &li = LIS->getInterval(v);
    if (VRM->hasPhys(v)) {
      Matrix->unassign(li);
      return true;
    }
    li.clear(); // RegAllocBase still owns the queue entry.
    return false;
  }
  void LRE_WillShrinkVirtReg(Register v) override {
    if (VRM->hasPhys(v)) {
      auto &li = LIS->getInterval(v);
      Matrix->unassign(li);
      enqueue(&li);
    }
  }
  // Materialize only dropped keep-arcs from the block's capacity-constrained
  // Flow plan. Ordinary assignments which already fit need no stack traffic.
  bool realizeGapPlan(const LiveInterval &li, LiveRangeEdit &edit) {
    Register reg = li.reg();
    if (VRM->getOriginal(reg) != reg || !gapPlan.hasDrops(reg))
      return false;
    const auto *rc = MRI->getRegClass(reg);
    MachineBasicBlock *block = LIS->intervalIsInOneMBB(li);
    if (!block || li.hasSubRanges() || rc->getCopyCost() < 0 ||
        LIS->isLiveInToMBB(li, block) || LIS->isLiveOutOfMBB(li, block))
      return false;

    SmallVector<std::pair<SlotIndex, MachineInstr *>, 16> uses;
    for (const MachineOperand &op : MRI->reg_operands(reg))
      if (op.isDebug() || op.getSubReg() || op.isUndef())
        return false;
    for (auto &mi : MRI->reg_nodbg_instructions(reg)) {
      if (mi.getParent() != block || mi.isInlineAsm() || mi.isMetaInstruction() ||
          mi.isBundled() || mi.isPHI() || mi.isTerminator() || mi.isCall())
        return false;
      uses.emplace_back(LIS->getInstructionIndex(mi).getBaseIndex(), &mi);
    }
    llvm::sort(uses, [](const auto &a, const auto &b) { return a.first < b.first; });
    uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
    struct Cut { unsigned index; const VNInfo *value; };
    SmallVector<Cut, 8> cuts;
    for (unsigned i = 1; i < uses.size(); ++i) {
      SlotIndex left = uses[i-1].first, right = uses[i].first;
      if (!gapPlan.drops(reg, left, right))
        continue;
      // Another allocation may already have folded or replaced a use. Check
      // that the same LLVM value still spans these two planned endpoints.
      const VNInfo *v = li.getVNInfoAt(left.getDeadSlot());
      if (v && v == li.getVNInfoAt(right) &&
          uses[i].second->readsWritesVirtualRegister(reg).first)
        cuts.push_back({i, v});
    }
    if (cuts.empty())
      return false;

    const auto &tii = *function->getSubtarget().getInstrInfo();
    auto &stacks = getAnalysis<LiveStacksWrapperLegacy>().getLS();
    Align alignment = TRI->getSpillAlign(*rc);
    if (!TRI->canRealignStack(*function))
      alignment = std::min(alignment, function->getSubtarget().getFrameLowering()->getStackAlign());
    int slot = function->getFrameInfo().CreateSpillStackObject(TRI->getSpillSize(*rc), alignment);
    auto &stackRange = stacks.getOrCreateInterval(slot, rc);
    auto *stackValue = stackRange.getNextValue(SlotIndex(), stacks.getVNInfoAllocator());
    SlotIndex firstStore, lastRead;
    const VNInfo *saved = nullptr;
    unsigned begin = 0;
    // Identify target-emitted instructions via their predecessor anchor. AVR
    // and other targets may emit more than one instruction per stack access.
    auto rename = [&](unsigned from, unsigned to, Register replacement) {
      for (unsigned j = from; j < to; ++j)
        for (auto &op : uses[j].second->operands())
          if (op.isReg() && op.getReg() == reg)
            op.setReg(replacement);
    };
    for (unsigned g = 0; g <= cuts.size(); ++g) {
      unsigned end = g < cuts.size() ? cuts[g].index : uses.size();
      auto *first = uses[begin].second;
      if (g && end == begin + 1) {
        SmallVector<unsigned, 4> ops;
        auto rw = first->readsWritesVirtualRegister(reg, &ops);
        if (rw.first && !rw.second) {
          if (auto *folded = foldSingleInstruction(tii, *first, ops, slot)) {
            lastRead = LIS->ReplaceMachineInstrInMaps(*first, *folded).getDeadSlot();
            first->eraseFromParent();
            // A pure use left the saved value unchanged for the next gap.
            begin = end;
            continue;
          }
        }
      }
      Register piece = edit.create();
      rename(begin, end, piece);
      if (g) {
        auto insertion = first->getIterator();
        auto previous = std::prev(insertion); // A left endpoint exists in this block.
        tii.loadRegFromStackSlot(*block, insertion, piece, slot, rc, Register());
        LIS->InsertMachineInstrRangeInMaps(std::next(previous), insertion);
        lastRead = LIS->getInstructionIndex(*std::prev(insertion)).getDeadSlot();
      }
      if (g < cuts.size() && saved != cuts[g].value) {
        auto previous = uses[end-1].second->getIterator();
        auto insertion = std::next(previous);
        // The newly added store extends the defining operand's lifetime.
        for (auto &op : previous->operands()) {
          if (op.isReg() && op.getReg() == piece) {
            if (op.isUse()) op.setIsKill(false);
            if (op.isDef()) op.setIsDead(false);
          }
        }
        tii.storeRegToStackSlot(*block, insertion, piece, true, slot, rc, Register());
        LIS->InsertMachineInstrRangeInMaps(std::next(previous), insertion);
        if (!firstStore.isValid())
          firstStore = LIS->getInstructionIndex(*std::next(previous)).getRegSlot();
        saved = cuts[g].value;
      }
      begin = end;
    }
    // Conservatively reserve the stack home through its last (possibly folded)
    // reload so stack-slot coloring cannot overlap it with another live value.
    stackRange.addSegment(LiveRange::Segment(firstStore, lastRead, stackValue));
    edit.calculateRegClassAndHint(*function, *weights);
    getAnalysis<LiveDebugVariablesWrapperLegacy>().getLDV().splitRegister(reg, edit.regs(), *LIS);
    gapSplits += cuts.size();
    return true;
  }

  bool rematerializeLocalLoad(const LiveInterval &li, LiveRangeEdit &edit) {
    Register r = li.reg();
    if (VRM->getOriginal(r) != r || li.hasSubRanges() ||
        function->getFunction().getSubprogram())
      return false;
    auto *def = LIS->getInstructionFromIndex(li.beginIndex());
    auto *block = LIS->intervalIsInOneMBB(li);
    if (!def || !block || def->getParent() != block || !def->canFoldAsLoad() ||
        !def->mayLoad() || def->mayStore() || def->isBundled() ||
        def->hasUnmodeledSideEffects() || def->memoperands_empty() ||
        def->hasOrderedMemoryRef() || def->getNumDefs() != 1 ||
        !def->getOperand(0).isReg() || def->getOperand(0).getReg() != r ||
        def->getOperand(0).getSubReg())
      return false;
    for (auto *mem : def->memoperands())
      if (!mem->isLoad() || mem->isStore() || mem->isAtomic() ||
          mem->isVolatile())
        return false;
    for (const auto &mo : def->operands())
      if (mo.isReg() && mo.isDef() && mo.getReg() != r)
        return false;
    // Only operands reading the original loaded value can be folded. Later
    // tied arithmetic definitions may reuse its virtual register number.
    SmallVector<MachineInstr *, 16> users;
    SmallVector<MachineInstr *, 16> later;
    for (const auto &mo : MRI->reg_operands(r))
      if (mo.isDebug() || mo.getSubReg() || mo.isUndef())
        return false;
    auto original = LIS->getInstructionIndex(*def);
    const VNInfo *initial = li.getVNInfoAt(original.getRegSlot());
    if (!initial)
      return false;
    SlotIndex last = original;
    bool needsRest = false;
    for (auto &mi : MRI->reg_nodbg_instructions(r)) {
      if (&mi == def)
        continue;
      if (mi.getParent() != block || mi.isInlineAsm() ||
          mi.isMetaInstruction() || mi.isBundled() || mi.isTerminator() ||
          mi.isCall())
        return false;
      auto idx = LIS->getInstructionIndex(mi);
      if (idx <= original)
        return false;
      auto access = mi.readsWritesVirtualRegister(r);
      if (!access.first || li.getVNInfoAt(idx) != initial) {
        later.push_back(&mi);
        needsRest = true;
        continue;
      }
      needsRest |= access.second;
      if (!VirtRegAuxInfo::allUsesAvailableAt(def, idx, *LIS, *MRI,
                                               *function->getSubtarget().getInstrInfo()))
        return false;
      last = std::max(last, idx);
      users.push_back(&mi);
    }
    if (users.empty())
      return false;
    // Prove the address still has the same value at each read (checked
    // above), and that no possible memory clobber crosses the reload.
    auto *aa = &getAnalysis<AAResultsWrapperPass>().getAAResults();
    for (auto it = std::next(def->getIterator());; ++it) {
      if (it->isDebugInstr())
        continue;
      if (it->isMetaInstruction() || it->isCall() || it->isInlineAsm() ||
          it->hasUnmodeledSideEffects() || it->hasOrderedMemoryRef() ||
          (it->mayStore() && it->mayAlias(aa, *def, true)))
        return false;
      if (LIS->getInstructionIndex(*it) == last)
        break;
    }
    const auto *tii = function->getSubtarget().getInstrInfo();
    Register rest;
    if (needsRest)
      rest = edit.create();
    for (auto *mi : later)
      for (auto &op : mi->operands())
        if (op.isReg() && op.getReg() == r)
          op.setReg(rest);
    for (auto *mi : users) {
      SmallVector<unsigned, 4> indices;
      bool updates = mi->readsWritesVirtualRegister(r, &indices).second;
      if (auto *fold = updates
                           ? nullptr
                           : foldSingleInstruction(*tii, *mi, indices, *def)) {
        LIS->ReplaceMachineInstrInMaps(*mi, *fold);
        mi->eraseFromParent();
      } else {
        Register fresh = updates ? rest : edit.create();
        auto *copy = function->CloneMachineInstr(def);
        copy->getOperand(0).setReg(fresh);
        for (auto &mo : copy->operands())
          if (mo.isReg() && mo.isUse())
            mo.setIsKill(false);
        block->insert(mi->getIterator(), copy);
        LIS->InsertMachineInstrInMaps(*copy);
        for (auto &op : mi->operands())
          if (op.isReg() && op.getReg() == r)
            op.setReg(fresh);
      }
    }
    edit.calculateRegClassAndHint(*function, *weights);
    getAnalysis<LiveDebugVariablesWrapperLegacy>().getLDV().splitRegister(r, edit.regs(), *LIS);
    def->getOperand(0).setIsDead(true);
    DeadRemats.insert(def);
    ++stableLoads;
    return true;
  }

  void spill(const LiveInterval &li, SmallVectorImpl<Register> &pieces) {
    LiveRangeEdit edit(&li, pieces, *function, *LIS, VRM, this, &DeadRemats);
    if (UseStableLoads && rematerializeLocalLoad(li, edit))
      return;
    if (realizeGapPlan(li, edit))
      return;
    writer->spill(edit);
  }
  using Placement = std::pair<LiveInterval *, MCRegister>;

  // Record each old assignment before a move. Trials see actual register-unit
  // interference, including overlaps between different target classes.
  void rollback(SmallVectorImpl<Placement> &history, size_t mark) {
    while (history.size() > mark) {
      auto [li, old] = history.pop_back_val();
      if (VRM->hasPhys(li->reg()))
        Matrix->unassign(*li);
      if (old)
        Matrix->assign(*li, old);
    }
  }

  bool place(LiveInterval &li, MCRegister phys, unsigned depth,
             SmallVectorImpl<Register> &locked,
             SmallVectorImpl<Placement> &history, unsigned &budget) {
    if (!budget || !permitsLocation(li.reg(), phys))
      return false;
    --budget;
    auto kind = Matrix->checkInterference(li, phys);
    if (kind != LiveRegMatrix::IK_Free &&
        (kind != LiveRegMatrix::IK_VirtReg || !depth))
      return false;
    SmallSetVector<Register, 8> blocking;
    if (kind == LiveRegMatrix::IK_VirtReg) {
      for (auto unit : TRI->regunits(phys)) {
        for (auto *r : Matrix->query(li, unit).interferingVRegs()) {
          if (llvm::is_contained(locked, r->reg()))
            return false;
          blocking.insert(r->reg());
        }
      }
    }
    size_t mark = history.size();
    for (Register reg : blocking) {
      auto &other = LIS->getInterval(reg);
      history.emplace_back(&other, VRM->getPhys(reg));
      Matrix->unassign(other);
    }
    history.emplace_back(&li, MCRegister());
    Matrix->assign(li, phys);
    locked.push_back(li.reg());
    for (Register r : blocking) {
      auto &other = LIS->getInterval(r);
      SmallVector<MCPhysReg, 32> pool;
      auto order = (*RegClassInfo).getOrder(MRI->getRegClass(r));
      if (!llvm::project_flow::collectAllocationHints(*TRI, r, order, pool, *function, VRM, Matrix)) {
        for (auto p : order)
          if (!llvm::is_contained(pool, p))
            pool.push_back(p);
      }
      bool found = false;
      for (MCRegister p : pool) {
        if (permitsLocation(r, p) &&
            Matrix->checkInterference(other, p) == LiveRegMatrix::IK_Free) {
          history.emplace_back(&other, MCRegister());
          Matrix->assign(other, p);
          found = true;
          break;
        }
      }
      if (!found) {
        for (MCRegister p : pool) {
          if (place(other, p, depth - 1, locked, history, budget)) {
            found = true;
            break;
          }
        }
      }
      if (!found) {
        locked.pop_back();
        rollback(history, mark);
        return false;
      }
    }
    locked.pop_back();
    return true;
  }
  // Count COPYs that vanish if this range takes P. Both ends may be aliases;
  // only exactly matching subregisters coalesce. Block frequency accounts for
  // copies executed on hot loop edges.
  double copyBenefit(const LiveInterval &li, MCRegister p) const {
    double benefit = 0;
    for (const MachineInstr &mi : MRI->reg_nodbg_instructions(li.reg())) {
      if (!mi.isCopy() || mi.getNumOperands() < 2)
        continue;
      const auto &dst = mi.getOperand(0), &src = mi.getOperand(1);
      const MachineOperand &own = dst.getReg() == li.reg() ? dst : src;
      const MachineOperand &other = dst.getReg() == li.reg() ? src : dst;
      if (own.getReg() != li.reg() || !other.getReg())
        continue;
      Register partner = other.getReg();
      if (partner.isVirtual()) {
        if (!VRM->hasPhys(partner))
          continue;
        partner = VRM->getPhys(partner);
      }
      MCRegister left =
          own.getSubReg() ? TRI->getSubReg(p, own.getSubReg()) : p;
      MCRegister right = other.getSubReg()
                             ? TRI->getSubReg(partner, other.getSubReg())
                             : MCRegister(partner);
      if (left && left == right)
        benefit +=
            frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent());
    }
    return benefit;
  }

  MCRegister assignedHome(Register v) const {
    if (v.isPhysical())
      return MCRegister(v);
    return VRM->hasPhys(v) ? VRM->getPhys(v) : MCRegister();
  }

  double loopGain(Register r, MCRegister p, bool skipAssignedCopies = false,
                  bool usePlannedHomes = true) const {
    auto home = [&](Register v) -> MCRegister {
      MCRegister actual = assignedHome(v);
      return actual || !usePlannedHomes ? actual : preferred.lookup(v);
    };
    return loopEdges.gain(r, p, home, [&](Register v) {
      return skipAssignedCopies && assignedHome(v);
    });
  }

  MCRegister cheapestFree(const LiveInterval &li, ArrayRef<MCPhysReg> order,
                          size_t hinted) const {
    MCRegister best;
    bool bestSavesTransfer = false;
    std::tuple<double, bool, bool, unsigned> bestScore;
    for (unsigned i = 0; i < order.size(); ++i) {
      MCRegister p = order[i];
      if (Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
        continue;
      MCRegister csr = (*RegClassInfo).getLastCalleeSavedAlias(p);
      bool firstSave =
          csr && !Matrix->isPhysRegUsed(csr) && !MRI->isPhysRegModified(csr);
      double saving = loopGain(li.reg(), p, UseCopyCost);
      if (UseCopyCost)
        saving += copyBenefit(li, p);
      double cost = (firstSave ? 2.0 : 0.0) - saving;
      auto score = std::make_tuple(cost, UseCopyCost && i >= hinted,
                                   p != preferred.lookup(li.reg()), i);
      if (!best || score < bestScore) {
        best = p;
        bestSavesTransfer = saving > 0;
        bestScore = score;
      }
    }
    return UseCopyCost || bestSavesTransfer ? best : MCRegister();
  }

  // Paying for a callee-save register is shared by all of its disjoint
  // intervals. Rehome the entire group transactionally, including a short
  // sequence of legal recolorings in the caller-saved bank when needed.
  void releaseCalleeSaves(bool priceRegions) {
    auto savedTransfers = [&]() {
      double sum = loopEdges.savedJumps([&](Register v) { return assignedHome(v); });
      for (const auto &bb : *function)
        for (const auto &mi : bb) {
          if (!mi.isCopy())
            continue;
          auto resolve = [&](const MachineOperand &op) -> MCRegister {
            Register r = op.getReg();
            if (!r)
              return MCRegister();
            if (r.isVirtual()) {
              if (!VRM->hasPhys(r))
                return MCRegister();
              r = VRM->getPhys(r);
            }
            return op.getSubReg() ? TRI->getSubReg(r, op.getSubReg())
                                  : MCRegister(r);
          };
          MCRegister left = resolve(mi.getOperand(0)),
                     right = resolve(mi.getOperand(1));
          if (left && left == right)
            sum += frequencies->getBlockFreqRelativeToEntryBlock(&bb);
        }
      return sum;
    };
    SmallVector<MCRegister, 8> saved;
    for (const MCPhysReg *p = TRI->getCalleeSavedRegs(function); p && *p; ++p) {
      if (MRI->isPhysRegModified(*p)) {
        // A fixed physical definition may anchor the entire prologue.
        if (priceRegions)
          return;
        continue;
      }
      if (Matrix->isPhysRegUsed(*p))
        saved.push_back(*p);
    }
    if (saved.empty())
      return;
    if (priceRegions) {
      localBlock.assign(MRI->getNumVirtRegs(), nullptr);
      for (unsigned i = 0; i < localBlock.size(); ++i) {
        Register v = Register::index2VirtReg(i);
        if (!VRM->hasPhys(v))
          continue;
        for (const auto &mi : MRI->reg_nodbg_instructions(v)) {
          auto *bb = mi.getParent();
          if (localBlock[i] && localBlock[i] != bb) {
            localBlock[i] = nullptr;
            break;
          }
          localBlock[i] = bb;
        }
      }
    }
    // LLVM's x86 prologue groups preserved registers at a common save point.
    // A single block containing all of their uses can be shrink-wrapped.
    auto preservationCost = [&]() {
      SmallSetVector<MCRegister, 8> used;
      const MachineBasicBlock *only = nullptr;
      bool entry = false;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        Register v = Register::index2VirtReg(i);
        if (!VRM->hasPhys(v))
          continue;
        auto csr = (*RegClassInfo).getLastCalleeSavedAlias(VRM->getPhys(v));
        if (!csr)
          continue;
        used.insert(csr);
        if (!localBlock[i] || (only && localBlock[i] != only))
          entry = true;
        only = localBlock[i];
      }
      double freq = entry || !only ? 1.0 : std::min(
          1.0, frequencies->getBlockFreqRelativeToEntryBlock(only));
      return 2.0 * used.size() * freq;
    };
    auto attempt = [&](MCRegister csr, const MachineBasicBlock *region) {
      SmallVector<LiveInterval *, 16> residents;
      for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
        Register r = Register::index2VirtReg(i);
        if (!VRM->hasPhys(r))
          continue;
        auto phys = VRM->getPhys(r);
        bool move = region ? (*RegClassInfo).getLastCalleeSavedAlias(phys) &&
                                 localBlock[i] != region
                           : TRI->regsOverlap(csr, phys);
        if (move)
          residents.push_back(&LIS->getInterval(r));
      }
      if (residents.empty())
        return;
      BitVector banned(TRI->getNumRegs());
      for (unsigned i = 1; i < TRI->getNumRegs(); ++i) {
        auto group = (*RegClassInfo).getLastCalleeSavedAlias(i);
        if ((csr && TRI->regsOverlap(csr, i)) ||
            (group && !Matrix->isPhysRegUsed(group) &&
             !MRI->isPhysRegModified(group)))
          banned.set(i);
      }
      double before = savedTransfers();
      double oldPreservation = priceRegions ? preservationCost() : 2.0;
      saveRegion = region;
      bannedLocations = &banned;
      unsigned budget = 512;
      SmallVector<Placement, 32> history;
      for (LiveInterval *li : residents) {
        history.emplace_back(li, VRM->getPhys(li->reg()));
        Matrix->unassign(*li);
      }
      llvm::sort(residents, [](const LiveInterval *a, const LiveInterval *b) {
        return a->getSize() > b->getSize();
      });
      bool success = true;
      SmallVector<Register, 8> locked;
      for (auto *li : residents) {
        auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(li->reg()));
        SmallVector<MCPhysReg, 32> order;
        if (!llvm::project_flow::collectAllocationHints(*TRI, li->reg(), pool, order, *function, VRM,
                                        Matrix))
          for (auto r : pool)
            if (!llvm::is_contained(order, r))
              order.push_back(r);
        bool found = false;
        for (unsigned depth : {0u, 2u, 4u}) {
          for (MCRegister r : order) {
            if (!banned.test(r) &&
                place(*li, r, depth, locked, history, budget)) {
              found = true;
              break;
            }
          }
          if (found || !budget)
            break;
        }
        if (!found) {
          success = false;
          break;
        }
      }
      if (success) {
        double afterPreservation = priceRegions ? preservationCost() : 0.0;
        success = afterPreservation < oldPreservation &&
                  savedTransfers() + oldPreservation - afterPreservation > before;
      }
      if (!success)
        rollback(history, 0);
      bannedLocations = nullptr;
      saveRegion = nullptr;
    };
    for (MCRegister r : saved)
      attempt(r, nullptr);
    if (priceRegions)
      for (const auto &bb : *function)
        if (frequencies->getBlockFreqRelativeToEntryBlock(&bb) < 1.0 &&
            llvm::is_contained(localBlock, &bb))
          attempt(MCRegister(), &bb);
    localBlock.clear();
  }

  // COPY operands whose partners were unassigned during the first pass now
  // have physical locations. Reevaluate these edges without changing a spill
  // or permitting interference. Each committed move strictly reduces the
  // weighted COPY count plus the cost of distinct used callee-save registers.
  void coalesceAssigned() {
    for (unsigned round = 0; round < 3; ++round) {
      bool improved = false;
      for (unsigned i = MRI->getNumVirtRegs(); i > 0; --i) {
        Register reg = Register::index2VirtReg(i - 1);
        if (!VRM->hasPhys(reg) || !LIS->hasInterval(reg))
          continue;
        LiveInterval &li = LIS->getInterval(reg);
        MCRegister old = VRM->getPhys(reg);
        Matrix->unassign(li);
        auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(reg));
        SmallVector<MCPhysReg, 32> order;
        bool fixed = llvm::project_flow::collectAllocationHints(*TRI, reg, pool, order, *function,
                                                VRM, Matrix);
        if (!fixed)
          for (MCRegister p : pool)
            if (!llvm::is_contained(order, p))
              order.push_back(p);
        auto score = [&](MCRegister p) {
          auto csr = (*RegClassInfo).getLastCalleeSavedAlias(p);
          bool newSave = csr && !Matrix->isPhysRegUsed(csr) &&
                         !MRI->isPhysRegModified(csr);
          return copyBenefit(li, p) + loopGain(reg, p, true, false) -
                 (newSave ? 2.0 : 0.0);
        };
        MCRegister choice = old;
        double best = score(old);
        for (MCRegister p : order) {
          if (p == old ||
              Matrix->checkInterference(li, p) != LiveRegMatrix::IK_Free)
            continue;
          double value = score(p);
          if (value > best) {
            best = value;
            choice = p;
          }
        }
        Matrix->assign(li, choice);
        improved |= choice != old;
      }
      if (!improved)
        break;
    }
  }

  MCRegister selectOrSplit(const LiveInterval &li,
                           SmallVectorImpl<Register> &pieces) override {
    // All values shared one capacity constraint. Committing its selected cuts
    // here prevents an early assignment from occupying capacity the solution
    // reserved for a different value later in this block.
    if (CommitGaps && gapPlan.hasDrops(li.reg()) && li.isSpillable() &&
        VRM->getOriginal(li.reg()) == li.reg()) {
      LiveRangeEdit edit(&li, pieces, *function, *LIS, VRM, this, &DeadRemats);
      if (realizeGapPlan(li, edit))
        return 0;
    }
    auto pool = (*RegClassInfo).getOrder(MRI->getRegClass(li.reg()));
    SmallVector<MCPhysReg, 32> order;
    bool fixedOrder = llvm::project_flow::collectAllocationHints(*TRI, li.reg(), pool, order,
                                                 *function, VRM, Matrix);
    size_t hinted = order.size();
    if (!fixedOrder) {
      for (auto r : pool)
        if (!llvm::is_contained(order, r))
          order.push_back(r);
    }
    if (!LocalOrder && (UseCopyCost || loopEdges.contains(li.reg()))) {
      if (MCRegister best = cheapestFree(li, order, hinted)) {
        accepted += best == preferred.lookup(li.reg());
        return best;
      }
    }
    MCRegister any, chosen;
    double cheapest = spillCost(li);
    SmallVector<Register> victims;
    for (MCRegister r : order) {
      auto kind = Matrix->checkInterference(li, r);
      if (kind == LiveRegMatrix::IK_Free) {
        if (LocalOrder || r == preferred.lookup(li.reg())) {
          accepted += r == preferred.lookup(li.reg());
          return r;
        }
        if (!any)
          any = r;
        continue;
      }
      if (any || kind != LiveRegMatrix::IK_VirtReg)
        continue;
      SmallSetVector<Register, 8> conflicts;
      double cost = 0;
      for (auto unit : TRI->regunits(r))
        for (const auto *blocked : Matrix->query(li, unit).interferingVRegs())
          if (conflicts.insert(blocked->reg()))
            cost += spillCost(*blocked);
      if (!conflicts.empty() && cost < cheapest) {
        cheapest = cost;
        chosen = r;
        victims.assign(conflicts.begin(), conflicts.end());
      }
    }
    if (any)
      return any;
    // AVR word operations use overlapping byte pairs. A spill-generated
    // unspillable interval may need another pair moved out of its way.
    const bool needsAVRPlacement =
        !li.isSpillable() && !chosen &&
        function->getTarget().getTargetTriple().getArch() == Triple::avr;
    if (RepairPressure || needsAVRPlacement) {
      unsigned budget = 400;
      SmallVector<Placement, 32> history;
      SmallVector<Register, 8> locked;
      for (MCRegister r : order) {
        auto &current = LIS->getInterval(li.reg());
        if (place(current, r, 4, locked, history, budget)) {
          Matrix->unassign(current);
          return r;
        }
      }
    }
    if (chosen) {
      for (Register v : victims) {
        if (!VRM->hasPhys(v))
          continue;
        auto &victim = LIS->getInterval(v);
        Matrix->unassign(victim);
        spill(victim, pieces);
      }
      if (Matrix->checkInterference(li, chosen) == LiveRegMatrix::IK_Free)
        return chosen;
    }
    if (!li.isSpillable())
      return ~0u;
    spill(li, pieces);
    return 0;
  }

  void writeReport() const {
    if (ReportPath.empty())
      return;
    const auto &frame = function->getFrameInfo();
    unsigned slots = 0, stores = 0, reloads = 0;
    for (int fi = 0; fi < frame.getObjectIndexEnd(); ++fi)
      slots += !frame.isDeadObjectIndex(fi) && frame.isSpillSlotObjectIndex(fi);
    for (const auto &bb : *function)
      for (const auto &mi : bb) {
        bool read = false, write = false;
        for (const auto *mem : mi.memoperands()) {
          auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(
              mem->getPseudoValue());
          if (fixed && fixed->getFrameIndex() >= 0 &&
              frame.isSpillSlotObjectIndex(fixed->getFrameIndex())) {
            read |= mem->isLoad();
            write |= mem->isStore();
          }
        }
        reloads += read;
        stores += write;
      }
    std::error_code error;
    raw_fd_ostream out(ReportPath, error, sys::fs::OF_Append);
    if (error)
      report_fatal_error(Twine("flow-ra report: ") + error.message());
    out << json::Value(json::Object{{"name", function->getName()},
                                    {"planned", preferred.size()},
                                    {"honored", accepted},
                                    {"gap_splits", gapSplits},
                                    {"gap_flow_plans", gapPlan.NumPlans},
                                    {"gap_flow_arcs", gapPlan.NumGaps},
                                    {"gap_flow_drops", gapPlan.NumDropped},
                                    {"stable_loads", stableLoads},
                                    {"spill_slots", slots},
                                    {"spill_stores", stores},
                                    {"reloads", reloads}})
        << '\n';
  }

public:
  static char ID;
  FlowRA() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "Flow register allocation"; }
  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().set(
        MachineFunctionProperties::Property::NoPHIs);
  }
  MachineFunctionProperties getClearedProperties() const override {
    return MachineFunctionProperties().set(
        MachineFunctionProperties::Property::IsSSA);
  }
  void getAnalysisUsage(AnalysisUsage &au) const override {
    au.setPreservesCFG();
    au.addRequired<AAResultsWrapperPass>();
    au.addPreserved<AAResultsWrapperPass>();
    au.addRequired<LiveIntervalsWrapperPass>();
    au.addPreserved<LiveIntervalsWrapperPass>();
    au.addPreserved<SlotIndexesWrapperPass>();
    au.addRequired<LiveDebugVariablesWrapperLegacy>();
    au.addPreserved<LiveDebugVariablesWrapperLegacy>();
    au.addRequired<MachineDominatorTreeWrapperPass>();
    au.addRequired<LiveStacksWrapperLegacy>();
    au.addPreserved<LiveStacksWrapperLegacy>();
    au.addRequired<MachineBlockFrequencyInfoWrapperPass>();
    au.addPreserved<MachineBlockFrequencyInfoWrapperPass>();
    au.addRequiredID(MachineDominatorsID);
    au.addPreservedID(MachineDominatorsID);
    au.addRequired<MachineLoopInfoWrapperPass>();
    au.addPreserved<MachineLoopInfoWrapperPass>();
    au.addRequired<MachineRegisterClassInfoWrapperPass>();
    au.addRequired<VirtRegMapWrapperLegacy>();
    au.addPreserved<VirtRegMapWrapperLegacy>();
    au.addRequired<LiveRegMatrixWrapperLegacy>();
    au.addPreserved<LiveRegMatrixWrapperLegacy>();
    MachineFunctionPass::getAnalysisUsage(au);
  }

  bool runOnMachineFunction(MachineFunction &mf) override {
    function = &mf;
    frequencies =
        &getAnalysis<MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    preferred.clear();
    accepted = gapSplits = stableLoads = 0;
    init(getAnalysis<VirtRegMapWrapperLegacy>().getVRM(),
         getAnalysis<LiveIntervalsWrapperPass>().getLIS(),
         getAnalysis<LiveRegMatrixWrapperLegacy>().getLRM(),
         getAnalysis<MachineRegisterClassInfoWrapperPass>().getRCI());
    VirtRegAuxInfo info(
        mf, *LIS, *VRM, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
        getAnalysis<MachineBlockFrequencyInfoWrapperPass>().getMBFI());
    weights = &info;
    info.calculateSpillWeightsAndHints();
    writer.reset(createInlineSpiller(
        {*LIS, getAnalysis<LiveStacksWrapperLegacy>().getLS(),
         getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree(), *frequencies},
        mf, *VRM, info, Matrix));
    loopEdges.build(mf, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
                    *LIS, *frequencies);

    std::map<unsigned, std::vector<Candidate>> classes;
    for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
      Register reg = Register::index2VirtReg(i);
      if (MRI->reg_nodbg_empty(reg) || !LIS->hasInterval(reg))
        continue;
      auto &li = LIS->getInterval(reg);
      if (!li.empty() && li.isSpillable())
        classes[MRI->getRegClass(reg)->getID()].push_back({&li, spillCost(li)});
    }
    for (auto &[id, group] : classes)
      planClass(group, TRI->getRegClass(id));
    gapPlan.build(mf, *LIS, (*RegClassInfo), *VRM, *frequencies);
    allocatePhysRegs();
    if (UseCopyCost) {
      // Splitting and spilling can replace the copies seen by the planner.
      loopEdges.build(mf, getAnalysis<MachineLoopInfoWrapperPass>().getLI(),
                      *LIS, *frequencies);
      coalesceAssigned();
    }
    // Leaf functions with no existing frame can avoid the entire prologue, or
    // pay it only in the branch whose local pressure requires it.
    const auto &triple = mf.getTarget().getTargetTriple();
    const auto *frame = mf.getSubtarget().getFrameLowering();
    bool priceRegions =
        triple.getArch() == Triple::x86_64 && !triple.isOSWindows() &&
        mf.getFunction().getCallingConv() == CallingConv::C &&
        !mf.getFrameInfo().hasCalls() && !mf.getFrameInfo().hasStackObjects() &&
        !mf.hasInlineAsm() && !mf.hasEHFunclets() && !frame->hasFP(mf) &&
        frame->enableShrinkWrapping(mf) &&
        getAnalysis<MachineLoopInfoWrapperPass>().getLI().empty();
    if (UseCopyCost || priceRegions)
      releaseCalleeSaves(priceRegions);
    postOptimization();
    writeReport();
    weights = nullptr;
    writer.reset();
    return true;
  }
};

char FlowRA::ID = 0;
FunctionPass *createFlowRA() { return new FlowRA(); }
RegisterRegAlloc allocator("project-flow", "Interval flow register allocator",
                           createFlowRA);
RegisterPass<FlowRA> pass("project-flow-ra", "Flow register allocation", false,
                          false);
} // namespace
