#ifndef PROJECT_FLOW_THUMB_LOOP_PRESSURE_H
#define PROJECT_FLOW_THUMB_LOOP_PRESSURE_H

#include "llvm/ADT/SetVector.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include <optional>

namespace llvm::project_flow {

// Reduce pressure before spill weights are computed. All transforms retain
// the original CFG and leave final placement to the ordinary Flow queue.
class ThumbLoopPressure {
  MachineFunction &mf;
  LiveIntervals *LIS;
  VirtRegMap *VRM;
  MachineRegisterInfo *MRI;
  const TargetRegisterInfo *TRI;
  const TargetInstrInfo &tii;
  const MachineLoopInfo &loops;

  // Thumb shifted-register operands encode LSL as 2 in the low three bits.
  static unsigned lslOperand(unsigned shift) { return (shift << 3) + 2; }

  // A separate live interval can spill across a high-pressure child loop
  // without forcing every use on the bypass path back through memory.
  // Restrict this to single-def values with enough loop reads to pay for
  // both boundary copies. Unused capacity can coalesce the copies away.
  void splitThumbLoopGaps(unsigned minReads) {
    SmallSetVector<Register, 32> candidates;
    for (unsigned i = 0; i < MRI->getNumVirtRegs(); ++i) {
      Register reg = Register::index2VirtReg(i);
      if (!LIS->hasInterval(reg) || !MRI->hasOneDef(reg) ||
          TRI->getSpillSize(*MRI->getRegClass(reg)) != 4 ||
          MRI->getRegClass(reg)->getCopyCost() < 0)
        continue;
      unsigned reads = 0;
      for (auto &use : MRI->use_nodbg_instructions(reg))
        reads += loops.getLoopFor(use.getParent()) != nullptr;
      if (reads >= minReads)
        candidates.insert(reg);
    }
    SmallSetVector<Register, 32> changed;
    for (auto *loop : loops.getLoopsInPreorder()) {
      auto *bb = loop->getHeader();
      auto *entry = loop->getLoopPreheader();
      auto *exit = loop->getUniqueExitBlock();
      if (loop->getNumBlocks() != 1 || !loop->getParentLoop() || !entry ||
          !exit || exit->pred_size() != 1 || exit->isEHPad() || entry->isEHPad())
        continue;
      SmallSetVector<Register, 32> active;
      for (const auto &mi : *bb)
        for (const auto &op : mi.operands())
          if (op.isReg() && op.getReg().isVirtual())
            active.insert(op.getReg());
      for (Register reg : candidates) {
        if (active.contains(reg))
          continue;
        auto &range = LIS->getInterval(reg);
        if (!LIS->isLiveInToMBB(range, bb) || !LIS->isLiveInToMBB(range, exit) ||
            range.hasSubRanges() || !range.isSpillable())
          continue;
        Register bridge = MRI->cloneVirtualRegister(reg);
        auto *save = BuildMI(*entry, entry->getFirstTerminator(), DebugLoc(),
                             tii.get(TargetOpcode::COPY), bridge).addReg(reg).getInstr();
        auto *restore = BuildMI(*exit, exit->SkipPHIsAndLabels(exit->begin()), DebugLoc(),
                                tii.get(TargetOpcode::COPY), reg).addReg(bridge).getInstr();
        LIS->InsertMachineInstrInMaps(*save);
        LIS->InsertMachineInstrInMaps(*restore);
        changed.insert(reg);
        LIS->createAndComputeVirtRegInterval(bridge);
      }
    }
    for (Register reg : changed) {
      MRI->clearKillFlags(reg);
      LIS->removeInterval(reg);
      auto &outer = LIS->createAndComputeVirtRegInterval(reg);
      SmallVector<LiveInterval *, 4> components;
      LIS->splitSeparateComponents(outer, components);
    }
    VRM->grow();
  }

  bool plainThumb(MachineInstr &mi, StringRef op) const {
    if (tii.getName(mi.getOpcode()) != op || mi.isBundled() || tii.isPredicated(mi) ||
        mi.getNumOperands() != mi.getNumExplicitOperands())
      return false;
    for (auto &operand : mi.operands())
      if (operand.isFI() || (operand.isReg() && operand.getReg() &&
          (!operand.getReg().isVirtual() || operand.getSubReg() || operand.isUndef())))
        return false;
    return true;
  }

  // Share one physical address across a chain of guarded loads. A shifted
  // register ADD costs no more instructions than the LSL it replaces.
  void shareThumbLoadBases() {
    unsigned add = 0, load = 0;
    for (unsigned i = 1; i < tii.getNumOpcodes(); ++i) {
      if (tii.getName(i) == "t2ADDrs") add = i;
      if (tii.getName(i) == "t2LDRi12") load = i;
    }
    if (!add || !load)
      return;
    struct Access {
      MachineInstr *read, *shift, *scale;
      Register index, base;
      unsigned amount, code;
    };
    auto match = [&](MachineInstr &mi) -> std::optional<Access> {
      if (!plainThumb(mi, "t2LDRs") || !mi.getOperand(1).isReg() ||
          !mi.getOperand(2).isReg() || !mi.getOperand(3).isImm())
        return std::nullopt;
      Register base = mi.getOperand(1).getReg(), idx = mi.getOperand(2).getReg();
      unsigned amount = mi.getOperand(3).getImm();
      if (!amount) {
        auto *shift = MRI->getUniqueVRegDef(idx);
        if (!shift || shift->getParent() != mi.getParent() || !plainThumb(*shift, "t2LSLri") ||
            !MRI->hasOneUse(idx))
          return std::nullopt;
        Register product = shift->getOperand(1).getReg();
        auto *scale = MRI->getUniqueVRegDef(product);
        if (!scale || scale->getParent() != mi.getParent() || !plainThumb(*scale, "t2ADDrs") ||
            !MRI->hasOneUse(product) || scale->getOperand(1).getReg() != scale->getOperand(2).getReg())
          return std::nullopt;
        unsigned code = scale->getOperand(3).getImm();
        amount = shift->getOperand(2).getImm();
        if ((code & 7) != 2 || code >= 96 || !amount || amount >= 12)
          return std::nullopt;
        return Access{&mi, shift, scale, scale->getOperand(1).getReg(), base, amount, code};
      }
      return Access{&mi, nullptr, nullptr, idx, base, amount, 0};
    };
    SmallSetVector<Register, 32> changed;
    auto erase = [&](MachineInstr *mi) {
      for (auto &op : mi->operands())
        if (op.isReg() && op.getReg().isVirtual())
          changed.insert(op.getReg());
      LIS->RemoveMachineInstrFromMaps(*mi);
      mi->eraseFromParent();
    };
    for (auto &bb : mf) {
      if (!loops.getLoopFor(&bb))
        continue;
      for (auto &mi : llvm::make_early_inc_range(bb)) {
        auto head = match(mi);
        if (!head)
          continue;
        auto sameValue = [&](Register r, MachineInstr *first, MachineInstr *other) {
          auto &li = LIS->getInterval(r);
          auto *value = li.getVNInfoAt(LIS->getInstructionIndex(*first));
          return value && value == li.getVNInfoAt(LIS->getInstructionIndex(*other));
        };
        // Follow only single-predecessor edges. The first load dominates
        // each later one, and both input values must still reach it.
        SmallVector<std::pair<Access, unsigned>, 4> group;
        auto *block = &bb;
        for (unsigned depth = 0; depth < 8; ++depth) {
          MachineBasicBlock *next = nullptr;
          for (auto *succ : block->successors()) {
            if (succ->pred_size() != 1 || succ == &bb)
              continue;
            for (auto &other : *succ) {
              auto tail = match(other);
              if (!tail || head->base != tail->base || head->code != tail->code ||
                  head->amount != tail->amount || !sameValue(head->base, &mi, &other))
                continue;
              auto *inc = MRI->getUniqueVRegDef(tail->index);
              if (!inc || inc->getParent() != succ || !plainThumb(*inc, "t2ADDri") ||
                  !inc->getOperand(1).isReg() || inc->getOperand(1).getReg() != head->index ||
                  !inc->getOperand(2).isImm() ||
                  !sameValue(head->index, head->scale ? head->scale : &mi, inc))
                continue;
              uint64_t offset = inc->getOperand(2).getImm();
              if (offset > 4095)
                continue;
              // (i + delta) * stride differs from i * stride by a
              // constant that must fit the unsigned 12-bit load offset.
              offset <<= head->amount;
              if (head->code)
                offset *= 1 + (1u << (head->code >> 3));
              if (offset > 4095)
                continue;
              group.push_back({*tail, unsigned(offset)});
              next = succ;
              break;
            }
            if (next)
              break;
          }
          if (!next)
            break;
          block = next;
        }
        // A simple indexed load needs an extra ADD at the head. Require
        // two later loads to amortize that instruction.
        if (group.empty() || (!head->scale && group.size() < 2))
          continue;
        Register src = head->scale ? head->scale->getOperand(0).getReg() : head->index;
        if (!MRI->constrainRegClass(head->base, tii.getRegClass(tii.get(add), 1)) ||
            !MRI->constrainRegClass(src, tii.getRegClass(tii.get(add), 2)))
          continue;
        Register address = MRI->createVirtualRegister(tii.getRegClass(tii.get(add), 0));
        auto *sum = BuildMI(bb, mi, mi.getDebugLoc(), tii.get(add), address)
                        .addReg(head->base).addReg(src).addImm(lslOperand(head->amount))
                        .addImm(14).addReg(0).addReg(0).getInstr();
        LIS->InsertMachineInstrInMaps(*sum);
        changed.insert(address);
        group.push_back({*head, 0});
        for (auto &[access, offset] : group) {
          auto *read = access.read;
          auto *replacement = BuildMI(*read->getParent(), *read, read->getDebugLoc(),
                                      tii.get(load), read->getOperand(0).getReg())
                                  .addReg(address).addImm(offset).addImm(14).addReg(0)
                                  .cloneMemRefs(*read).getInstr();
          LIS->InsertMachineInstrInMaps(*replacement);
          erase(read);
          if (access.shift) {
            erase(access.shift);
            if (access.scale != head->scale)
              erase(access.scale);
          }
          if (access.index != head->index && MRI->use_empty(access.index))
            erase(MRI->getUniqueVRegDef(access.index));
        }
      }
      VRM->grow();
      for (Register reg : changed) {
        MRI->clearKillFlags(reg);
        if (LIS->hasInterval(reg))
          LIS->removeInterval(reg);
        if (!MRI->reg_nodbg_empty(reg))
          LIS->createAndComputeVirtRegInterval(reg);
      }
      changed.clear();
    }
  }

  // Replace a latch recurrence with seed + step * index. Prefer an
  // equivalent address already formed in the header. Materialize one-use
  // offsets at the consumer when doing so won't enter a deeper loop.
  void rematThumbIVs() {
    unsigned lsl = 0, sub = 0, addr = 0;
    for (unsigned i = 1; i < tii.getNumOpcodes(); ++i) {
      if (tii.getName(i) == "t2LSLri") lsl = i;
      if (tii.getName(i) == "t2SUBri") sub = i;
      if (tii.getName(i) == "t2ADDrs") addr = i;
    }
    if (!lsl || !sub || !addr)
      return;
    for (auto *loop : loops.getLoopsInPreorder()) {
      auto *entry = loop->getLoopPreheader();
      auto *header = loop->getHeader();
      auto *latch = loop->getLoopLatch();
      if (!entry || !latch || latch == header || loop->isInnermost() ||
          llvm::any_of(latch->successors(), [&](const auto *succ) {
            return succ != header && loop->contains(succ);
          }))
        continue;
      auto initial = [&](Register r, MachineInstr *step) -> MachineInstr * {
        MachineInstr *init = nullptr;
        for (auto &def : MRI->def_instructions(r)) {
          if (&def == step)
            continue;
          if (def.getParent() != entry || init)
            return nullptr;
          init = &def;
        }
        return init;
      };
      auto literal = [&](MachineInstr &mi) -> std::optional<int32_t> {
        if (plainThumb(mi, "t2MVNi") && mi.getOperand(1).isImm())
          return ~int32_t(mi.getOperand(1).getImm());
        if ((plainThumb(mi, "t2MOVi") || plainThumb(mi, "t2MOVi32imm")) && mi.getOperand(1).isImm())
          return int32_t(mi.getOperand(1).getImm());
        return std::nullopt;
      };
      // After two-address rewriting a header COPY can snapshot the old
      // counter before its increment. Require the zero seed and a single
      // backedge so this snapshot is the iteration number modulo 2^32.
      Register index, next;
      for (auto &mi : *header) {
        if (!plainThumb(mi, "t2ADDri") || !mi.getOperand(1).isReg() ||
            !mi.getOperand(2).isImm() || mi.getOperand(2).getImm() != 1)
          continue;
        Register dst = mi.getOperand(0).getReg(), src = mi.getOperand(1).getReg();
        auto *snap = MRI->getUniqueVRegDef(src);
        auto *init = initial(dst, &mi);
        if (snap && snap->getParent() == header && plainThumb(*snap, "COPY") &&
            snap->getOperand(1).getReg() == dst && init && literal(*init) == 0 &&
            LIS->getInstructionIndex(*snap) < LIS->getInstructionIndex(mi)) {
          index = src;
          next = dst;
          break;
        }
      }
      if (!index)
        continue;
      DenseMap<unsigned, Register> scaled;
      scaled[1] = index;
      for (auto &mi : *header) {
        if (!plainThumb(mi, "t2ADDrs") || mi.getOperand(1).getReg() != index ||
            mi.getOperand(2).getReg() != index || !mi.getOperand(3).isImm())
          continue;
        unsigned code = mi.getOperand(3).getImm();
        Register dst = mi.getOperand(0).getReg();
        if ((code & 7) == 2 && code < 256 && MRI->hasOneDef(dst))
          scaled[1u + (1u << (code >> 3))] = dst;
      }
      SmallSetVector<Register, 32> changed;
      for (auto &mi : llvm::make_early_inc_range(*latch)) {
        if (!plainThumb(mi, "t2ADDri") || !mi.getOperand(1).isReg() ||
            !mi.getOperand(2).isImm() || mi.getOperand(2).getImm() <= 0)
          continue;
        Register reg = mi.getOperand(0).getReg();
        if (reg != mi.getOperand(1).getReg() || MRI->getRegClass(reg) != MRI->getRegClass(index))
          continue;
        auto *init = initial(reg, &mi);
        if (!init)
          continue;
        SmallSetVector<MachineInstr *, 8> uses;
        bool valid = true;
        for (auto &op : MRI->use_operands(reg)) {
          auto *use = op.getParent();
          if (use == &mi)
            continue;
          if (op.isDebug() || use->isBundled() || use->getParent() == header || use->getParent() == latch ||
              !loop->contains(use->getParent()))
            valid = false;
          uses.insert(use);
        }
        if (!valid || uses.empty())
          continue;
        unsigned step = mi.getOperand(2).getImm();
        unsigned shift = llvm::countr_zero(step);
        Register factor = scaled.lookup(step >> shift);
        if (!factor || MRI->getRegClass(factor) != MRI->getRegClass(index))
          continue;
        auto seed = literal(*init);
        Register base;
        if (!seed && plainThumb(*init, "COPY")) {
          base = init->getOperand(1).getReg();
          if (!MRI->hasOneDef(base) || MRI->getRegClass(base) != MRI->getRegClass(index))
            continue;
        } else if (!seed)
          continue;
        auto &block = uses.size() == 1 && loops.getLoopFor(uses.front()->getParent()) == loop
                          ? *uses.front()->getParent() : *header;
        auto pos = &block == header ? header->getFirstTerminator() : uses.front()->getIterator();
        auto insert = [&](MachineInstrBuilder builder) {
          LIS->InsertMachineInstrInMaps(*builder.getInstr());
        };
        auto arithmetic = [&](MachineInstrBuilder builder) {
          insert(builder.addImm(14).addReg(0).addReg(0));
        };
        if (seed == 1 && step == 1) {
          insert(BuildMI(block, pos, DebugLoc(), tii.get(TargetOpcode::COPY), reg).addReg(next));
          changed.insert(next);
        } else if (base) {
          Register available;
          for (auto &def : *header)
            if (plainThumb(def, "t2ADDrs") && def.getOperand(1).getReg() == base &&
                def.getOperand(2).getReg() == factor &&
                def.getOperand(3).getImm() == lslOperand(shift) &&
                MRI->hasOneDef(def.getOperand(0).getReg()))
              available = def.getOperand(0).getReg();
          if (available) {
            insert(BuildMI(block, pos, DebugLoc(), tii.get(TargetOpcode::COPY), reg)
                       .addReg(available));
            changed.insert(available);
          } else
            arithmetic(BuildMI(block, pos, DebugLoc(), tii.get(addr), reg)
                           .addReg(base).addReg(factor).addImm(lslOperand(shift)));
          changed.insert(base);
        } else if (seed && shift && *seed <= 0 && *seed >= -4095 && uses.size() == 1 &&
                   // Conservative subset of Thumb modified immediates.
                   (!*seed || (unsigned(-*seed) >> llvm::countr_zero(unsigned(-*seed))) <= 255)) {
          Register temp = *seed ? MRI->cloneVirtualRegister(reg) : reg;
          arithmetic(BuildMI(block, pos, DebugLoc(), tii.get(lsl), temp)
                         .addReg(factor).addImm(shift));
          if (*seed) {
            arithmetic(BuildMI(block, pos, DebugLoc(), tii.get(sub), reg)
                           .addReg(temp).addImm(-*seed));
            changed.insert(temp);
          }
        } else
          continue;
        changed.insert(factor);
        changed.insert(reg);
        for (auto *old : {init, &mi}) {
          LIS->RemoveMachineInstrFromMaps(*old);
          old->eraseFromParent();
        }
      }
      VRM->grow();
      for (Register reg : changed) {
        MRI->clearKillFlags(reg);
        if (LIS->hasInterval(reg))
          LIS->removeInterval(reg);
        LIS->createAndComputeVirtRegInterval(reg);
      }
    }
  }

public:
  enum class Order { Default, SpillWeight, GlobalLength };

  // Decide once per function before enqueueing the first interval. These
  // empirical Cortex-M33 thresholds approximate two sources of pressure:
  // ranges crossing calls in large CFGs and temporaries in unrolled blocks.
  static Order allocationOrder(const MachineFunction &mf, const MachineLoopInfo &loops) {
    if (loops.empty() || mf.hasInlineAsm() || mf.hasEHFunclets())
      return Order::Default;
    unsigned depth = 0, longest = 0;
    for (const auto &bb : mf) {
      const unsigned level = loops.getLoopDepth(&bb);
      if (!level)
        continue;
      depth = std::max(depth, level);
      unsigned length = 0;
      for (const auto &mi : bb)
        length += !mi.isMetaInstruction();
      longest = std::max(longest, length);
    }
    if (longest >= 16 && mf.size() >= 64 && mf.getRegInfo().getNumVirtRegs() >= 512 &&
        mf.getFrameInfo().hasCalls())
      return Order::SpillWeight;
    if (depth != 1 || longest < 64)
      return Order::Default;

    const auto &tii = *mf.getSubtarget().getInstrInfo();
    bool arithmetic = false, saturates = false;
    bool byteLoads = false, wordLoads = false;
    for (const auto &bb : mf) {
      for (const auto &mi : bb) {
        if (mi.isMetaInstruction())
          continue;
        const StringRef op = tii.getName(mi.getOpcode());
        arithmetic |= op.contains("MUL") || op.contains("MLA") ||
                      op.contains("ADC") || op.contains("SBC");
        saturates |= op.contains("SAT") || op.contains("QADD") || op.contains("QSUB");
        byteLoads |= op.contains("LDRB") || op.contains("LDRSB");
        wordLoads |= op.starts_with("t2LDR") && !op.contains("LDRB") &&
                     !op.contains("LDRS") && !op.contains("LDRH");
      }
    }
    // Prioritize costly ranges in multiply and carry chains. Keep local
    // order for saturating recurrences, which reuse successive results.
    if (arithmetic)
      return saturates ? Order::Default : Order::SpillWeight;
    // Mixed-width table lookups benefit from allocating long-lived bases
    // first, while retaining definition order for the short local values.
    return byteLoads && wordLoads ? Order::GlobalLength : Order::Default;
  }

  ThumbLoopPressure(MachineFunction &f, LiveIntervals &lis, VirtRegMap &vrm,
                    const MachineLoopInfo &info)
      : mf(f), LIS(&lis), VRM(&vrm), MRI(&f.getRegInfo()),
        TRI(f.getSubtarget().getRegisterInfo()), tii(*f.getSubtarget().getInstrInfo()),
        loops(info) {}

  void run(unsigned minReads) {
    if (mf.getFunction().getSubprogram() || mf.hasInlineAsm() || mf.hasEHFunclets() ||
        mf.getFrameInfo().hasCalls())
      return;
    // Only pay for this planning in deep nests where several sibling
    // paths compete for the same long-lived registers.
    if (llvm::count_if(loops.getLoopsInPreorder(), [](const auto *loop) {
          return loop->getLoopDepth() >= 3;
        }) < 2)
      return;
    rematThumbIVs();
    shareThumbLoadBases();
    splitThumbLoopGaps(minReads);
  }
};

} // namespace llvm::project_flow
#endif
