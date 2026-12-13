#ifndef PROJECT_FLOW_ALLOCATION_HINTS_H
#define PROJECT_FLOW_ALLOCATION_HINTS_H

#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"

namespace llvm::project_flow {
inline bool collectAllocationHints(const TargetRegisterInfo &tri, Register reg,
                                   ArrayRef<MCPhysReg> order,
                                   SmallVectorImpl<MCPhysReg> &hints,
                                   const MachineFunction &mf,
                                   const VirtRegMap *vrm = nullptr,
                                   const LiveRegMatrix *matrix = nullptr) {
  SmallSetVector<MCPhysReg, 16> ordered;
  bool fixed = tri.getRegAllocationHints(reg, order, ordered, mf, vrm, matrix);
  hints.assign(ordered.begin(), ordered.end());
  return fixed;
}
}
#endif
