// Estimate compressed instruction sizes and taken-edge fetch costs using the
// target encoder's MachineInstr size query for the proposed physical operands.
#ifndef PROJECT_FLOW_RISCV_FETCH_COSTS_H
#define PROJECT_FLOW_RISCV_FETCH_COSTS_H

#include "AllocationHints.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/Support/Alignment.h"
#include <tuple>
#include <vector>

namespace llvm::project_flow {

class RISCVFetchCosts {
  using Score = std::tuple<double, double, unsigned>;
  struct Entry {
    MachineInstr *instruction;
    unsigned size;
    double frequency;
  };
  struct Block {
    unsigned begin, end, alignment;
    double frequency, incoming;
  };
  struct Move {
    const LiveInterval *value;
    MCRegister from, to;
  };
  MachineFunction &mf;
  VirtRegMap &vrm;
  LiveIntervals &lis;
  LiveRegMatrix &matrix;
  RegisterClassInfo &classes;
  const TargetRegisterInfo &tri;
  const TargetInstrInfo &tii;
  unsigned mode;
  unsigned returnFetchMode;
  bool allowSwaps;
  bool hotFirst;
  bool tryCompactPairs;
  bool removeCopies;
  bool compactMemory;
  bool permuteSavedHomes;
  bool commuteCompressedOps;
  unsigned permutationOrdinal;
  std::vector<Entry> entries;
  std::vector<Block> blocks;
  std::vector<SmallVector<unsigned, 4>> uses;

  MCRegister home(const MachineOperand &op, Register changed,
                  MCRegister candidate) const {
    const Register value = op.getReg();
    if (!value)
      return {};
    MCRegister result = value.isPhysical() ? value.asMCReg()
        : (value == changed ? candidate : (vrm.hasPhys(value) ? vrm.getPhys(value) : MCRegister()));
    return result && op.getSubReg() ? tri.getSubReg(result, op.getSubReg()) : result;
  }

  bool canCommuteForEncoding(const MachineInstr &mi) const {
    if (!commuteCompressedOps || !mi.isCommutable() || mi.getNumExplicitOperands() != 3 ||
        !mi.getOperand(0).isReg() || !mi.getOperand(1).isReg() || !mi.getOperand(2).isReg() ||
        mi.isRegTiedToDefOperand(1) || mi.isRegTiedToDefOperand(2))
      return false;
    const StringRef op = tii.getName(mi.getOpcode());
    return op == "ADD" || op == "AND" || op == "OR" || op == "XOR";
  }

  unsigned encodedSize(MachineInstr &mi, Register changed = {}, MCRegister candidate = {},
                       bool *commute = nullptr) const {
    if (mi.isFullCopy()) {
      auto dst = home(mi.getOperand(0), changed, candidate);
      auto src = home(mi.getOperand(1), changed, candidate);
      return dst && dst == src ? 0 : 2;
    }
    if (mi.isInlineAsm() || mi.isBundled() || mi.isCall() ||
        llvm::any_of(mi.operands(), [](const auto &op) { return op.isFI(); }))
      return tii.getInstSizeInBytes(mi);
    SmallVector<std::pair<MachineOperand *, Register>, 4> original;
    // Pass a fully physical instruction to the same query LLVM uses for
    // branch relaxation. Restore operands before visiting liveness again.
    for (auto &op : mi.operands()) {
      if (!op.isReg() || !op.getReg().isVirtual() || op.getSubReg())
        continue;
      if (const auto assigned = home(op, changed, candidate)) {
        original.emplace_back(&op, op.getReg());
        op.setReg(assigned);
      }
    }
    auto bytes = tii.getInstSizeInBytes(mi);
    if (bytes == 4 && canCommuteForEncoding(mi)) {
      const auto dst = mi.getOperand(0).getReg();
      auto &lhs = mi.getOperand(1);
      auto &rhs = mi.getOperand(2);
      const auto left = lhs.getReg();
      const auto right = rhs.getReg();
      if (dst.isPhysical() && left.isPhysical() && dst == right && dst != left) {
        lhs.setReg(right);
        rhs.setReg(left);
        const unsigned reversed = tii.getInstSizeInBytes(mi);
        lhs.setReg(left);
        rhs.setReg(right);
        if (reversed < bytes) {
          bytes = reversed;
          if (commute)
            *commute = true;
        }
      }
    }
    for (auto [op, value] : original)
      op->setReg(value);
    return bytes;
  }

  void collect(const MachineBlockFrequencyInfo &freq) {
    const auto *prob = freq.getMBPI();
    for (auto &bb : mf) {
      const unsigned begin = entries.size();
      const auto frequency = freq.getBlockFreqRelativeToEntryBlock(&bb);
      for (auto &mi : bb) {
        if (mi.isMetaInstruction() || mi.isDebugInstr())
          continue;
        for (const auto &op : mi.operands()) {
          if (!op.isReg() || !op.getReg().isVirtual() || op.getSubReg())
            continue;
          auto &affected = uses[op.getReg().virtRegIndex()];
          if (affected.empty() || affected.back() != entries.size())
            affected.push_back(entries.size());
        }
        entries.push_back({&mi, encodedSize(mi), frequency});
      }
      double taken = 0;
      if (prob)
        for (auto *pred : bb.predecessors()) {
          if (pred->getNextNode() == &bb && pred->canFallThrough())
            continue;
          auto edge = prob->getEdgeProbability(pred, &bb);
          taken += freq.getBlockFreqRelativeToEntryBlock(pred) * edge.getNumerator() /
                   edge.getDenominator();
        }
      blocks.push_back({begin, unsigned(entries.size()), unsigned(bb.getAlignment().value()),
                        frequency, taken});
    }
  }

  Score costAt(unsigned offset) const {
    const unsigned start = offset;
    double weightedBytes = 0, fetch = 0, issue = 0;
    for (const auto &block : blocks) {
      const unsigned blockStart = offset = alignTo(offset, block.alignment);
      // Count the fetch words the block actually touches instruction by
      // instruction. A 32-bit instruction that starts in the second half of a
      // word needs two of them, so widening a hot instruction at such an
      // offset is charged even when the block's overall span is unchanged.
      unsigned slots = 0;
      for (unsigned i = block.begin; i < block.end; ++i) {
        const auto &entry = entries[i];
        if (!entry.size)
          continue;
        weightedBytes += block.frequency * entry.size;
        if (removeCopies)
          issue += block.frequency;
        slots += entry.size >= 4 && (offset & 3u) == 2 ? 2u : 1u;
        offset += entry.size;
      }
      const unsigned length = offset - blockStart;
      if (mode > 1 && length) {
        const unsigned aligned = (length + 3) >> 2;
        if (slots > aligned)
          fetch += block.incoming * (slots - aligned);
        if (mode == 4 && mf.getAlignment() < Align(4))
          fetch += block.incoming;
      }
    }
    return {issue + fetch, weightedBytes, offset - start};
  }

  Score cost() const {
    const bool aligned = mf.getAlignment() >= Align(4);
    if (!returnFetchMode)
      return costAt(mode == 3 && !aligned ? 2 : 0);
    if (aligned || returnFetchMode == 2)
      return costAt(0);
    if (returnFetchMode == 3)
      return costAt(2);
    const auto [cycles0, bytes0, size0] = costAt(0);
    const auto [cycles2, bytes2, size2] = costAt(2);
    return {std::max(cycles0, cycles2), (bytes0 + bytes2) / 2, std::max(size0, size2)};
  }

  RISCVFetchCosts(MachineFunction &f, VirtRegMap &v, LiveIntervals &l,
                  LiveRegMatrix &m, RegisterClassInfo &c, unsigned setting)
      : mf(f), vrm(v), lis(l), matrix(m), classes(c), tri(*f.getSubtarget().getRegisterInfo()),
        tii(*f.getSubtarget().getInstrInfo()),
        mode(setting >= 25 ? 3 : (setting == 13 || setting == 17 || setting == 21 ? 2
             : (setting >= 14 ? 2 : (setting <= 4 ? setting : 2 + (setting - 5) % 2)))),
        returnFetchMode(setting >= 25 ? 0 : (setting >= 17 ? (setting - 17) % 4
                                                         : (setting >= 14 ? setting - 13 : 0))),
        allowSwaps(setting >= 5), hotFirst(setting >= 7), tryCompactPairs(setting >= 9),
        removeCopies(setting >= 11), compactMemory(setting == 13),
        permuteSavedHomes(setting >= 17), commuteCompressedOps(setting >= 21 && setting < 25),
        permutationOrdinal(setting >= 25 ? setting - 24 : 0),
        uses(f.getRegInfo().getNumVirtRegs()) {}

  bool allowsSizeChange(const Entry &entry, unsigned previous) const {
    return !entry.instruction->isCopy() || entry.size == previous ||
           (removeCopies && entry.size == 0);
  }

  SmallVector<unsigned, 32> searchOrder() const {
    SmallVector<unsigned, 32> order;
    for (unsigned i = 0; i < uses.size(); ++i)
      if (!uses[i].empty())
        order.push_back(i);
    if (hotFirst) {
      std::vector<double> weights(uses.size());
      for (unsigned index : order)
        for (unsigned occurrence : uses[index])
          weights[index] += entries[occurrence].frequency;
      llvm::stable_sort(order, [&](unsigned a, unsigned b) {
        return weights[a] > weights[b];
      });
    }
    return order;
  }

  SmallVector<MCPhysReg, 32> candidates(Register value) const {
    ArrayRef<MCPhysReg> pool = classes.getOrder(mf.getRegInfo().getRegClass(value));
    SmallVector<MCPhysReg, 32> order;
    if (!collectAllocationHints(tri, value, pool, order, mf, &vrm, &matrix))
      for (auto candidate : pool)
        if (!llvm::is_contained(order, candidate))
          order.push_back(candidate);
    return order;
  }

  unsigned recolor() {
    const auto &mri = mf.getRegInfo();
    auto current = cost();
    unsigned changed = 0;
    for (unsigned i : searchOrder()) {
      Register value = Register::index2VirtReg(i);
      if (!vrm.hasPhys(value) || !lis.hasInterval(value))
        continue;
      auto &interval = lis.getInterval(value);
      const auto old = vrm.getPhys(value);
      if (interval.hasSubRanges() || !tri.isGeneralPurposeRegisterClass(mri.getRegClass(value)))
        continue;
      const auto order = candidates(value);
      SmallVector<unsigned, 4> original;
      for (auto index : uses[i])
        original.push_back(entries[index].size);
      matrix.unassign(interval);
      const auto oldSave = classes.getLastCalleeSavedAlias(old);
      const bool keepsSave = oldSave && !matrix.isPhysRegUsed(oldSave) &&
                             !mri.isPhysRegModified(oldSave);
      auto best = current;
      MCRegister winner = old;
      for (MCRegister candidate : order) {
        if (candidate == old ||
            matrix.checkInterference(interval, candidate) != LiveRegMatrix::IK_Free)
          continue;
        const auto saved = classes.getLastCalleeSavedAlias(candidate);
        if (saved != oldSave && (keepsSave ||
            (saved && !matrix.isPhysRegUsed(saved) && !mri.isPhysRegModified(saved))))
          continue;
        bool preservesCopies = true;
        for (unsigned j = 0; j < uses[i].size(); ++j) {
          auto &entry = entries[uses[i][j]];
          entry.size = encodedSize(*entry.instruction, value, candidate);
          if (!allowsSizeChange(entry, original[j]))
            preservesCopies = false;
        }
        if (!preservesCopies)
          continue;
        auto estimate = cost();
        if (estimate < best) {
          best = estimate;
          winner = candidate;
        }
      }
      for (auto index : uses[i])
        entries[index].size = encodedSize(*entries[index].instruction, value, winner);
      matrix.assign(interval, winner);
      current = best;
      changed += winner != old;
    }
    return changed;
  }

  const LiveInterval *singleOccupant(const LiveInterval &value, MCRegister candidate) {
    const LiveInterval *found = nullptr;
    for (auto unit : tri.regunits(candidate))
      for (const auto *occupant : matrix.query(value, unit).interferingVRegs(2)) {
        if (found && occupant != found)
          return nullptr;
        found = occupant;
      }
    return found;
  }

  unsigned swapOccupiedHomes() {
    auto current = cost();
    unsigned changed = 0;
    for (unsigned i : searchOrder()) {
      const auto value = Register::index2VirtReg(i);
      if (!vrm.hasPhys(value) || !lis.hasInterval(value))
        continue;
      const auto &first = lis.getInterval(value);
      if (first.hasSubRanges() ||
          !tri.isGeneralPurposeRegisterClass(mf.getRegInfo().getRegClass(value)))
        continue;
      const auto old = vrm.getPhys(value);
      for (MCRegister candidate : candidates(value)) {
        if (candidate == old ||
            matrix.checkInterference(first, candidate) != LiveRegMatrix::IK_VirtReg)
          continue;
        const auto *second = singleOccupant(first, candidate);
        if (!second || second->hasSubRanges() || vrm.getPhys(second->reg()) != candidate ||
            !llvm::is_contained(candidates(second->reg()), old))
          continue;
        if (!tryPlacement({{&first, old, candidate}, {second, candidate, old}}, current))
          continue;
        changed += 2;
        break;
      }
    }
    return changed;
  }

  bool tryPlacement(ArrayRef<Move> moves, Score &current, const Entry *mustShrink = nullptr,
                    unsigned *ordinal = nullptr) {
    const auto &mri = mf.getRegInfo();
    auto saved = [&](MCRegister reg) {
      return matrix.isPhysRegUsed(reg) || mri.isPhysRegModified(reg);
    };
    SmallMapVector<MCRegister, bool, 8> savedBefore;
    for (const auto &move : moves)
      for (auto phys : {move.from, move.to})
        if (auto alias = classes.getLastCalleeSavedAlias(phys))
          savedBefore.insert({alias, saved(alias)});
    for (const auto &move : moves)
      matrix.unassign(*move.value);
    unsigned assigned = 0;
    for (const auto &move : moves) {
      if (matrix.checkInterference(*move.value, move.to) != LiveRegMatrix::IK_Free)
        break;
      matrix.assign(*move.value, move.to);
      ++assigned;
    }
    if (assigned == moves.size() &&
        llvm::all_of(savedBefore, [&](auto item) { return saved(item.first) == item.second; }) &&
        (!mustShrink || encodedSize(*mustShrink->instruction) < mustShrink->size)) {
      SmallSetVector<unsigned, 16> affected;
      for (const auto &move : moves)
        for (unsigned index : uses[move.value->reg().virtRegIndex()])
          affected.insert(index);
      SmallVector<unsigned, 16> sizes;
      bool preservesCopies = true;
      bool changedSize = false;
      for (unsigned index : affected) {
        auto &entry = entries[index];
        sizes.push_back(entry.size);
        entry.size = encodedSize(*entry.instruction);
        if (entry.size != sizes.back()) {
          changedSize = true;
          if (!allowsSizeChange(entry, sizes.back()))
            preservesCopies = false;
        }
      }
      if (preservesCopies && changedSize) {
        const auto estimate = cost();
        const bool accept = ordinal ? --*ordinal == 0 : estimate < current;
        if (accept) {
          current = estimate;
          return true;
        }
      }
      for (auto [index, size] : llvm::zip_equal(affected, sizes))
        entries[index].size = size;
    }
    for (const auto &move : moves.take_front(assigned))
      matrix.unassign(*move.value);
    for (const auto &move : moves)
      matrix.assign(*move.value, move.from);
    return false;
  }

  static bool compressedRegister(const TargetRegisterInfo &tri, MCRegister reg) {
    StringRef name = tri.getName(reg);
    unsigned index;
    return name.consume_front("X") && !name.getAsInteger(10, index) &&
           index >= 8 && index <= 15;
  }

  unsigned exchangeCalleeSavedGroups() {
    SmallMapVector<MCRegister, SmallVector<const LiveInterval *, 4>, 16> groups;
    const auto &mri = mf.getRegInfo();
    for (unsigned i = 0; i < mri.getNumVirtRegs(); ++i) {
      const Register value = Register::index2VirtReg(i);
      if (!vrm.hasPhys(value) || !lis.hasInterval(value) ||
          !tri.isGeneralPurposeRegisterClass(mri.getRegClass(value)))
        continue;
      const auto physical = vrm.getPhys(value);
      if (classes.getLastCalleeSavedAlias(physical))
        groups[physical].push_back(&lis.getInterval(value));
    }
    auto best = cost();
    unsigned remaining = permutationOrdinal;
    auto tryCycle = [&](ArrayRef<MCRegister> cycle) {
      SmallVector<Move, 16> moves;
      for (unsigned i = 0; i < cycle.size(); ++i) {
        const auto old = cycle[i];
        const auto next = cycle[(i + 1) % cycle.size()];
        for (const auto *range : groups.lookup(old)) {
          if (range->hasSubRanges() || !llvm::is_contained(candidates(range->reg()), next))
            return 0u;
          moves.push_back({range, old, next});
        }
      }
      return tryPlacement(moves, best, nullptr, permutationOrdinal ? &remaining : nullptr)
                 ? unsigned(moves.size()) : 0u;
    };
    for (const auto &[compact, values] : groups) {
      if (!compressedRegister(tri, compact))
        continue;
      for (const auto &[wide, other] : groups) {
        if (compressedRegister(tri, wide))
          continue;
        if (auto changed = tryCycle({compact, wide}))
          return changed;
        for (const auto &[third, ranges] : groups) {
          if (third == compact || third == wide)
            continue;
          if (auto changed = tryCycle({compact, wide, third}))
            return changed;
          if (auto changed = tryCycle({compact, third, wide}))
            return changed;
        }
      }
    }
    return 0;
  }

  SmallVector<SmallVector<Move, 2>, 8> compactHomes(const LiveInterval &value) {
    SmallVector<SmallVector<Move, 2>, 8> sets;
    const auto old = vrm.getPhys(value.reg());
    for (MCRegister candidate : candidates(value.reg())) {
      if (candidate == old || !compressedRegister(tri, candidate))
        continue;
      const auto conflict = matrix.checkInterference(value, candidate);
      if (conflict == LiveRegMatrix::IK_Free) {
        sets.push_back({{&value, old, candidate}});
        continue;
      }
      if (conflict != LiveRegMatrix::IK_VirtReg)
        continue;
      const auto *occupant = singleOccupant(value, candidate);
      if (occupant && !occupant->hasSubRanges() && vrm.getPhys(occupant->reg()) == candidate &&
          llvm::is_contained(candidates(occupant->reg()), old))
        sets.push_back({{&value, old, candidate}, {occupant, candidate, old}});
    }
    return sets;
  }

  unsigned compressPair(const Entry &entry, Score &current) {
    if (entry.size != 4 || entry.instruction->isCopy())
      return 0;
    SmallSetVector<Register, 4> operands;
    for (const auto &op : entry.instruction->operands())
      if (op.isReg() && op.getReg().isVirtual() && !op.getSubReg() && vrm.hasPhys(op.getReg()) &&
          lis.hasInterval(op.getReg()) && !compressedRegister(tri, vrm.getPhys(op.getReg())) &&
          !lis.getInterval(op.getReg()).hasSubRanges())
        operands.insert(op.getReg());
    if (operands.size() != 2)
      return 0;
    const auto left = compactHomes(lis.getInterval(operands[0]));
    const auto right = compactHomes(lis.getInterval(operands[1]));
    for (const auto &a : left) {
      for (const auto &b : right) {
        if (llvm::any_of(a, [&](auto x) {
              return llvm::any_of(b, [&](auto y) { return x.value == y.value; });
            }))
          continue;
        SmallVector<Move, 4> moves(a.begin(), a.end());
        moves.append(b);
        if (tryPlacement(moves, current, &entry))
          return moves.size();
      }
    }
    return 0;
  }

  unsigned compressPairs() {
    unsigned changed = 0;
    auto current = cost();
    if (compactMemory) {
      SmallVector<const Entry *, 32> memory;
      for (const auto &entry : entries)
        if (entry.size == 4 && entry.instruction->mayLoadOrStore() &&
            !entry.instruction->isCall() && !entry.instruction->isInlineAsm())
          memory.push_back(&entry);
      llvm::stable_sort(memory, [](const auto *a, const auto *b) {
        return a->frequency > b->frequency;
      });
      for (const auto *entry : memory)
        changed += compressPair(*entry, current);
      return changed;
    }
    for (const auto &block : blocks) {
      if (block.incoming) {
        auto body = ArrayRef(entries).slice(block.begin, block.end - block.begin);
        auto first = llvm::find_if(body, [](const Entry &entry) { return entry.size != 0; });
        if (first != body.end())
          changed += compressPair(*first, current);
      }
    }
    return changed;
  }

public:
  // A compressed instruction can shift a taken target by half a fetch word.
  // Set the alignment before collect() so the placement search sees the same
  // boundary as the assembler. Padding can itself execute on fallthrough.
  static void alignHotTargets(MachineFunction &mf, const MachineLoopInfo &loops,
                              const MachineBlockFrequencyInfo &freq) {
    if (mf.getFunction().hasMinSize())
      return;
    unsigned depth = 0;
    bool branchingInner = false;
    for (auto *loop : loops.getLoopsInPreorder()) {
      depth = std::max(depth, loop->getLoopDepth());
      branchingInner |= loop->isInnermost() && loop->getNumBlocks() > 1;
    }
    // Leave straight-line streaming nests compact. Bound the amount of
    // padding in deep functions with many possible paths.
    if ((!branchingInner && depth > 1) || (depth >= 3 && mf.size() >= 64))
      return;

    const auto &tii = *mf.getSubtarget().getInstrInfo();
    bool load = false, store = false, byteLoad = false;
    bool divide = false, multiply = false, shift = false, logic = false;
    unsigned instructions = 0, branches = 0;
    for (auto &bb : mf) {
      const bool inLoop = loops.getLoopFor(&bb) != nullptr;
      for (auto &mi : bb) {
        // Local loop frequencies miss recursive and indirect call traffic.
        if (mi.isCall() && llvm::none_of(mi.operands(), [&](const auto &op) {
              return op.isSymbol() || (op.isGlobal() && op.getGlobal() != &mf.getFunction());
            }))
          return;
        if (!inLoop || mi.isMetaInstruction())
          continue;
        ++instructions;
        branches += mi.isConditionalBranch();
        load |= mi.mayLoad() && !mi.hasOrderedMemoryRef();
        store |= mi.mayStore() && !mi.isCall();
        StringRef name = tii.getName(mi.getOpcode());
        divide |= name.starts_with("DIV");
        multiply |= name.starts_with("MUL");
        shift |= name == "SLLI" || name == "SRLI";
        logic |= name == "OR" || name == "XOR";
        byteLoad |= name == "LBU" || name == "LB";
      }
    }
    // Spend padding around ordinary loads or long-latency divides. A
    // halfword of padding per target is costly in dense branch chains.
    if ((!load && !divide) || (branches > 1 && 4 * branches >= instructions))
      return;
    // Favor compact code for straight-line word transfers and shallow
    // byte shuffles. Padding one loop can shift later loops in the function.
    if ((!branchingInner && store && !byteLoad && !multiply && !divide) ||
        (depth == 1 && logic && shift && byteLoad))
      return;

    const Align word(4);
    for (auto &bb : mf) {
      if (bb.getAlignment() >= word || !loops.getLoopFor(&bb) ||
          freq.getBlockFreqRelativeToEntryBlock(&bb) < 1 ||
          llvm::any_of(bb, [](const auto &mi) { return mi.isCall(); }))
        continue;
      // In branching arithmetic loops avoid issuing padding on fallthrough.
      if (!load && branchingInner && bb.getPrevNode() && bb.getPrevNode()->canFallThrough())
        continue;
      if (llvm::any_of(bb.predecessors(), [&](auto *pred) {
            return pred->getNextNode() != &bb || !pred->canFallThrough();
          })) {
        bb.setAlignment(word);
        mf.ensureAlignment(word);
      }
    }
  }

  static unsigned run(MachineFunction &mf, VirtRegMap &vrm, LiveIntervals &lis,
                      LiveRegMatrix &matrix, RegisterClassInfo &classes,
                      const MachineBlockFrequencyInfo &frequencies, unsigned mode) {
    RISCVFetchCosts estimate(mf, vrm, lis, matrix, classes, mode);
    estimate.collect(frequencies);
    auto changed = estimate.recolor();
    if (estimate.allowSwaps)
      changed += estimate.swapOccupiedHomes();
    if (estimate.tryCompactPairs)
      changed += estimate.compressPairs();
    if (estimate.permuteSavedHomes)
      changed += estimate.exchangeCalleeSavedGroups();
    if (estimate.commuteCompressedOps)
      for (const auto &entry : estimate.entries) {
        bool commute = false;
        estimate.encodedSize(*entry.instruction, {}, {}, &commute);
        if (commute)
          estimate.tii.commuteInstruction(*entry.instruction, false, 1, 2);
      }
    return changed;
  }
};

} // namespace llvm::project_flow
#endif
