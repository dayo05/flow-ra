// Pick physical sources for independent undef uses after the final coloring.
#ifndef PROJECT_FLOW_UNDEF_INPUT_COSTS_H
#define PROJECT_FLOW_UNDEF_INPUT_COSTS_H
#include "llvm/ADT/STLExtras.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>

namespace llvm::project_flow {

inline unsigned preferReadyUndefInputs(llvm::MachineFunction &mf,
                                       const llvm::VirtRegMap &vrm,
                                       const llvm::RegisterClassInfo &classes) {
  if (mf.getTarget().getTargetTriple().getArch() != Triple::x86_64)
    return 0;
  const auto &sti = mf.getSubtarget();
  const auto &tri = *sti.getRegisterInfo();
  const auto &tii = *sti.getInstrInfo();
  auto &mri = mf.getRegInfo();
  auto eligible = [](const MachineOperand &mo) {
    return mo.isReg() && mo.isUse() && mo.isUndef() && !mo.isImplicit() &&
           !mo.isTied() && !mo.getSubReg() && mo.getReg().isVirtual();
  };
  auto assigned = [&](const MachineOperand &mo) -> MCRegister {
    Register reg = mo.getReg();
    MCRegister home = reg.isVirtual() ? vrm.getPhys(reg) : reg.asMCReg();
    return home && mo.getSubReg() ? tri.getSubReg(home, mo.getSubReg()) : home;
  };

  TargetSchedModel sched;
  sched.init(&sti);
  const unsigned width = std::max(1u, sched.getIssueWidth());
  const bool hasSchedule = sched.hasInstrSchedModelOrItineraries();
  unsigned changed = 0;
  for (auto &bb : mf) {
    if (llvm::none_of(bb, [&](const MachineInstr &mi) {
          return !mi.isMetaInstruction() &&
                 llvm::any_of(mi.operands(), eligible);
        }))
      continue;
    // Time estimates start afresh at each block. Zero means no local producer.
    SmallVector<unsigned> ready(tri.getNumRegUnits(), 0);
    for (const auto &in : bb.liveins())
      for (MCRegUnit u : tri.regunits(in.PhysReg))
        ready[static_cast<unsigned>(u)] = 1;
    auto writtenAt = [&](MCRegister reg) {
      unsigned time = 0;
      if (reg)
        for (MCRegUnit u : tri.regunits(reg))
          time = std::max(time, ready[static_cast<unsigned>(u)]);
      return time;
    };
    unsigned issued = 0;
    for (auto &mi : bb) {
      if (mi.isMetaInstruction())
        continue;
      if (mi.isCall() || mi.isInlineAsm() || mi.isBundled() ||
          llvm::any_of(mi.operands(),
                       [](const auto &mo) { return mo.isRegMask(); })) {
        std::fill(ready.begin(), ready.end(), 0);
        continue;
      }
      unsigned start = 1 + issued / width;
      if (!mi.isCopy())
        ++issued;
      for (const auto &mo : mi.operands())
        if (mo.isReg() && mo.readsReg())
          start = std::max(start, writtenAt(assigned(mo)));
      // A real input must already be available for this instruction to issue.
      // Reusing it for an undef input cannot add a longer dependency.
      for (const auto &mo : mi.operands())
        if (mo.isReg() && mo.readsReg())
          if (MCRegister r = assigned(mo))
            for (MCRegUnit u : tri.regunits(r))
              if (!ready[static_cast<unsigned>(u)])
                ready[static_cast<unsigned>(u)] = start;

      const auto &desc = mi.getDesc();
      if (!mi.isPseudo() && !mi.isTerminator() &&
          !mi.hasUnmodeledSideEffects() && !desc.hasExtraSrcRegAllocReq() &&
          !desc.hasExtraDefRegAllocReq() &&
          llvm::none_of(mi.all_defs(),
                        [](const auto &d) { return d.isEarlyClobber(); })) {
        unsigned n = std::min<unsigned>(desc.getNumOperands(),
                                        mi.getNumExplicitOperands());
        for (unsigned i = mi.getNumExplicitDefs(); i < n; ++i) {
          auto &mo = mi.getOperand(i);
          if (!eligible(mo) ||
              desc.operands()[i].OperandType != MCOI::OPERAND_REGISTER)
            continue;
          // Multiple undef reads of the same vreg must agree, e.g. XOR u,u.
          if (llvm::any_of(mi.operands(), [&](const auto &other) {
                return &other != &mo && other.isReg() &&
                       other.getReg() == mo.getReg();
              }))
            continue;
          const auto *rc = mri.getRegClass(mo.getReg());
          const auto *constraint = mi.getRegClassConstraint(i, &tii, &tri);
          if (!constraint || tri.getRegSizeInBits(*rc).getKnownMinValue() <= 8)
            continue;
          auto order = classes.getOrder(rc);
          if (order.empty())
            continue;
          MCRegister original = assigned(mo);
          if (!original)
            original = order.front();
          MCRegister best = original;
          unsigned at = writtenAt(original);
          // Only break an estimated stall with a known producer. An input
          // with no known local definition can already be ready at entry.
          if (at <= start)
            continue;
          unsigned bestCost = at;
          for (MCRegister p : order) {
            if (!constraint->contains(p))
              continue;
            unsigned time = writtenAt(p);
            if (!time)
              continue;
            unsigned cost = std::max(start, time);
            if (cost < bestCost) {
              best = p;
              bestCost = cost;
              if (cost == start)
                break;
            }
          }
          if (best != original) {
            // The undef read has no live range; this neither writes the chosen
            // register nor interferes with its current value. Preserve isUndef.
            mo.setReg(best);
            mo.setIsKill(false);
            ++changed;
          }
        }
      }
      for (const auto &mo : mi.operands()) {
        if (!mo.isReg() || !mo.isUse() || !mo.isUndef())
          continue;
        MCRegister r = assigned(mo);
        if (!r && eligible(mo)) {
          auto order = classes.getOrder(mri.getRegClass(mo.getReg()));
          if (!order.empty())
            r = order.front();
        }
        start = std::max(start, writtenAt(r));
      }
      unsigned latency = mi.isCopy()   ? 0
                         : hasSchedule ? sched.computeInstrLatency(&mi)
                                       : 1;
      for (const auto &mo : mi.operands())
        if (mo.isReg() && mo.isDef())
          if (MCRegister r = assigned(mo))
            for (MCRegUnit u : tri.regunits(r))
              ready[static_cast<unsigned>(u)] = start + latency;
    }
  }
  return changed;
}
} // namespace llvm::project_flow
#endif
