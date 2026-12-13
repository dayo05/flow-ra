#ifndef PROJECT_FLOW_SPILL_SLOT_LIVENESS_H
#define PROJECT_FLOW_SPILL_SLOT_LIVENESS_H

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"

namespace llvm::project_flow {

// An address use or an unrecognized access excludes the slot entirely.
inline SmallVector<std::pair<MachineInstr *, Register>, 16>
unreadSpillStores(MachineFunction &mf,
                  function_ref<bool(const MachineInstr &, int)> isFullAccess,
                  bool includePhysical = false) {
  const auto &frame = mf.getFrameInfo();
  SmallVector<std::pair<MachineInstr *, Register>, 16> dead;
  if (mf.hasInlineAsm() || mf.hasEHFunclets() || frame.isFrameAddressTaken())
    return dead;

  struct Access {
    MachineInstr *instruction;
    Register stored;
    unsigned slot;
  };
  const auto &tii = *mf.getSubtarget().getInstrInfo();
  const unsigned count = frame.getObjectIndexEnd();
  const unsigned blocks = mf.getNumBlockIDs();
  BitVector unknown(count);
  SmallVector<SmallVector<Access, 8>, 8> accesses(blocks);
  for (auto &block : mf) {
    for (auto &mi : block) {
      int slot = -1;
      Register stored, loaded;
      if (!mi.isBundled() && !mi.hasUnmodeledSideEffects() &&
          !mi.hasOrderedMemoryRef() && !tii.isPredicated(mi)) {
        if (mi.mayStore() && !mi.mayLoad())
          stored = tii.isStoreToStackSlot(mi, slot);
        else if (mi.mayLoad() && !mi.mayStore())
          loaded = tii.isLoadFromStackSlot(mi, slot);
      }
      if (!(stored || loaded) || !isFullAccess(mi, slot))
        slot = -1;
      const auto markUnknown = [&](int fi) {
        if (fi >= 0 && fi != slot && frame.isSpillSlotObjectIndex(fi))
          unknown.set(fi);
      };
      for (const auto &operand : mi.operands())
        if (operand.isFI())
          markUnknown(operand.getIndex());
      for (const auto *mem : mi.memoperands())
        if (const auto *fixed = dyn_cast_or_null<FixedStackPseudoSourceValue>(mem->getPseudoValue()))
          markUnknown(fixed->getFrameIndex());
      if (slot >= 0)
        accesses[block.getNumber()].push_back({&mi, stored, unsigned(slot)});
    }
  }

  SmallVector<BitVector, 16> liveIn(blocks, BitVector(count));
  SmallVector<BitVector, 16> writes(blocks, BitVector(count));
  SmallVector<BitVector, 16> reads(blocks, BitVector(count));
  for (const auto &block : mf) {
    const unsigned index = block.getNumber();
    for (const auto &access : accesses[index]) {
      if (unknown.test(access.slot))
        continue;
      if (access.stored)
        writes[index].set(access.slot);
      else if (!writes[index].test(access.slot))
        reads[index].set(access.slot);
    }
  }

  const auto liveOnExit = [&](const MachineBasicBlock &block) {
    BitVector live(count);
    for (const auto *successor : block.successors())
      live |= liveIn[successor->getNumber()];
    return live;
  };
  bool changed;
  do {
    changed = false;
    for (const auto &block : llvm::reverse(mf)) {
      const unsigned index = block.getNumber();
      BitVector live = liveOnExit(block);
      live.reset(writes[index]);
      live |= reads[index];
      if (live != liveIn[index]) {
        liveIn[index] = std::move(live);
        changed = true;
      }
    }
  } while (changed);

  for (const auto &block : mf) {
    BitVector live = liveOnExit(block);
    for (const auto &access : llvm::reverse(accesses[block.getNumber()])) {
      if (unknown.test(access.slot))
        continue;
      if (access.stored) {
        if (!live.test(access.slot) && (includePhysical || access.stored.isVirtual()))
          dead.emplace_back(access.instruction, access.stored);
        live.reset(access.slot);
      } else {
        live.set(access.slot);
      }
    }
  }
  return dead;
}

} // namespace llvm::project_flow
#endif
