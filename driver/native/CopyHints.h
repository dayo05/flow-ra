// Copy hint reconciliation adapted from LLVM 19.1.7 RegAllocGreedy.cpp.
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See llvm19/LICENSE.TXT for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#ifndef PROJECT_FLOW_COPY_HINTS_H
#define PROJECT_FLOW_COPY_HINTS_H

#include "AllocationHints.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"

namespace llvm::project_flow {

// When a missed hint's blockers have moved, its current register may now
// be free for a whole chain of copies. Equal-cost moves can expose the next
// copy in that chain. Each register is visited at most once per root.
inline unsigned reconcileCopies(ArrayRef<Register> roots, VirtRegMap &vrm,
                                LiveIntervals &lis, LiveRegMatrix &matrix,
                                RegisterClassInfo &classes,
                                MachineBlockFrequencyInfo &frequencies) {
  auto &mf = vrm.getMachineFunction();
  auto &mri = mf.getRegInfo();
  const auto &tii = *mf.getSubtarget().getInstrInfo();
  const auto &tri = *mf.getSubtarget().getRegisterInfo();
  unsigned moves = 0;
  for (Register root : roots) {
    if (!vrm.hasPhys(root))
      continue;
    MCRegister desired = vrm.getPhys(root);
    SmallSet<Register, 8> visited;
    SmallVector<Register, 8> todo{root};
    visited.insert(root);
    while (!todo.empty()) {
      Register reg = todo.pop_back_val();
      if (!vrm.hasPhys(reg))
        continue;
      auto &li = lis.getInterval(reg);
      MCRegister old = vrm.getPhys(reg);
      if (old != desired &&
          (!mri.getRegClass(reg)->contains(desired) ||
           matrix.checkInterference(li, desired) != LiveRegMatrix::IK_Free))
        continue;

      SmallVector<Register, 8> partners;
      BlockFrequency oldCost, newCost;
      for (const auto &mi : mri.reg_nodbg_instructions(reg)) {
        if (!tii.isFullCopyInstr(mi))
          continue;
        Register other = mi.getOperand(0).getReg();
        if (other == reg)
          other = mi.getOperand(1).getReg();
        if (other == reg || !other)
          continue;
        MCRegister home = other.isPhysical() ? other.asMCReg() : vrm.getPhys(other);
        auto weight = frequencies.getBlockFreq(mi.getParent());
        if (home != old)
          oldCost += weight;
        if (home != desired)
          newCost += weight;
        if (other.isVirtual())
          partners.push_back(other);
      }
      if (old != desired) {
        if (newCost > oldCost)
          continue;
        // A target can impose a hard allocation order narrower than the class.
        auto raw = classes.getOrder(mri.getRegClass(reg));
        if (!llvm::is_contained(raw, desired))
          continue;
        SmallVector<MCPhysReg, 8> hints;
        if (llvm::project_flow::collectAllocationHints(tri, reg, raw, hints, mf, &vrm, &matrix) &&
            !llvm::is_contained(hints, desired))
          continue;
        matrix.unassign(li);
        matrix.assign(li, desired);
        ++moves;
      }
      for (Register other : partners)
        if (visited.insert(other).second)
          todo.push_back(other);
    }
  }
  return moves;
}
} // namespace llvm::project_flow
#endif
