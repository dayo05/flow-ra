// Promote an AMD64 integer spill only when a general-purpose register is
// available for its entire live range, including the intervening CFG edges.
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/Pass.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <map>
#include <vector>
using namespace llvm;
namespace {
struct Home {
  MCRegister full, low;
};
struct Ref {
  MachineInstr *mi;
  int fiOperand;
  bool load, store, move;
  unsigned width, regOpcode;
};
class SpillResidency : public MachineFunctionPass {
  MachineFunction *mf;
  const TargetRegisterInfo *tri;
  const TargetInstrInfo *tii;
  StringMap<unsigned> opcodes, registers;
  std::vector<Home> homes;
  DenseMap<const MachineInstr *, uint32_t> unavailable;
  struct Slot {
    int fi, size;
    std::vector<Ref> refs;
    bool valid = true;
  };
  void indexTarget() {
    opcodes.clear();
    registers.clear();
    homes.clear();
    for (unsigned i = 0; i < tii->getNumOpcodes(); ++i)
      opcodes[tii->getName(i)] = i;
    for (unsigned i = 1; i < tri->getNumRegs(); ++i)
      registers[tri->getName(i)] = i;
    for (auto pair : {std::pair{"RAX", "EAX"},
                      {"RCX", "ECX"},
                      {"RDX", "EDX"},
                      {"RSI", "ESI"},
                      {"RDI", "EDI"},
                      {"RBX", "EBX"},
                      {"RBP", "EBP"}})
      homes.push_back(
          {registers.lookup(pair.first), registers.lookup(pair.second)});
    for (unsigned i = 8; i < 16; ++i) {
      std::string r = "R" + std::to_string(i);
      homes.push_back({registers.lookup(r), registers.lookup(r + "D")});
    }
  }
  bool classify(MachineInstr &mi, int n, int size, Ref &ref) const {
    StringRef op = tii->getName(mi.getOpcode());
    if (mi.isDebugInstr() || mi.isBundled() || mi.getPreInstrSymbol() ||
        mi.getPostInstrSymbol() || mi.hasUnmodeledSideEffects() ||
        n + 4 >= int(mi.getNumOperands()) || !mi.getOperand(n + 1).isImm() ||
        mi.getOperand(n + 1).getImm() != 1 || !mi.getOperand(n + 2).isReg() ||
        mi.getOperand(n + 2).getReg() || !mi.getOperand(n + 3).isImm() ||
        mi.getOperand(n + 3).getImm() || !mi.getOperand(n + 4).isReg() ||
        mi.getOperand(n + 4).getReg())
      return false;
    for (const MachineMemOperand *m : mi.memoperands())
      if (m->isVolatile() || m->isAtomic())
        return false;
    bool readForm = op.ends_with("rm"), writeForm = op.ends_with("mr");
    if (!readForm && !writeForm)
      return false;
    StringRef stem = op.drop_back(2);
    int width = stem.ends_with("32") ? 4 : stem.ends_with("64") ? 8 : 0;
    if (!width || width > size)
      return false;
    StringRef base = stem.drop_back(2);
    bool move = base == "MOV";
    if (!move && base != "ADD" && base != "SUB" && base != "IMUL" &&
        base != "AND" && base != "OR" && base != "XOR")
      return false;
    // A narrow write must not destroy an older high half of a larger home.
    if (writeForm && width != size)
      return false;
    unsigned rr = opcodes.lookup((stem + "rr").str());
    if (!rr)
      return false;
    ref = {&mi, n, readForm || !move, writeForm, move, unsigned(width), rr};
    return true;
  }
  void computeUnavailable() {
    unavailable.clear();
    auto &mri = mf->getRegInfo();
    // A register not yet saved by the function must preserve its incoming
    // value even when there are no explicit MIR operands for the caller.
    uint32_t blocked = 0;
    const MCPhysReg *saved = tri->getCalleeSavedRegs(mf);
    for (unsigned i = 0; i < homes.size(); ++i) {
      const auto reg = homes[i].full;
      if (!reg || mri.isReserved(reg)) {
        blocked |= 1u << i;
        continue;
      }
      for (const MCPhysReg *p = saved; *p; ++p)
        if (tri->regsOverlap(*p, reg) && !mri.isPhysRegUsed(*p))
          blocked |= 1u << i;
    }
    for (auto &bb : *mf) {
      LivePhysRegs live(*tri);
      live.addLiveOutsNoPristines(bb);
      for (auto &mi : llvm::reverse(bb)) {
        uint32_t mask = blocked;
        for (unsigned i = 0; i < homes.size(); ++i) {
          MCRegister r = homes[i].full;
          if (!(mask & (1u << i)) &&
              (!live.available(mri, r) || mi.readsRegister(r, tri) ||
               mi.modifiesRegister(r, tri)))
            mask |= 1u << i;
        }
        live.stepBackward(mi);
        for (unsigned i = 0; i < homes.size(); ++i)
          if (!(mask & (1u << i)) && !live.available(mri, homes[i].full))
            mask |= 1u << i;
        unavailable[&mi] = mask;
      }
    }
  }
  // A just-stored full-width GPR already contains the value that an adjacent
  // reload would write back to that same GPR. The stack copy remains available
  // to later folded uses. A 32-bit load also clears the upper half, so it
  // requires a different proof and is deliberately excluded here.
  bool forwardAdjacentStore(Slot &slot) {
    bool changed = false;
    for (size_t i = 1; i < slot.refs.size();) {
      const Ref &store = slot.refs[i - 1], &load = slot.refs[i];
      if (!store.move || !store.store || store.width != 8 ||
          !load.move || !load.load || load.width != 8 ||
          store.mi->getNextNode() != load.mi ||
          load.mi->getNumOperands() != load.mi->getNumExplicitOperands()) {
        ++i;
        continue;
      }
      auto &src = store.mi->getOperand(store.fiOperand + 5);
      const auto &dst = load.mi->getOperand(0);
      if (!src.isReg() || !dst.isReg() || !dst.isDef() || !src.isUse() ||
          src.isUndef() || !src.getReg().isPhysical() || src.getSubReg() ||
          dst.getSubReg() || src.getReg() != dst.getReg()) {
        ++i;
        continue;
      }
      src.setIsKill(false);
      load.mi->eraseFromParent();
      slot.refs.erase(slot.refs.begin() + i);
      changed = true;
    }
    return changed;
  }
  bool promote(Slot &slot) {
    DenseMap<MachineInstr *, Ref *> byMI;
    for (Ref &r : slot.refs)
      byMI[r.mi] = &r;
    DenseMap<MachineBasicBlock *, bool> in;
    bool changed;
    do {
      changed = false;
      for (auto &bb : llvm::reverse(*mf)) {
        bool live = llvm::any_of(bb.successors(),
                                 [&](auto *s) { return in.lookup(s); });
        for (auto &mi : llvm::reverse(bb))
          if (auto *r = byMI.lookup(&mi))
            live = r->load || (live && !r->store);
        if (live != in.lookup(&bb)) {
          in[&bb] = live;
          changed = true;
        }
      }
    } while (changed);
    if (in.lookup(&mf->front()))
      return false;
    uint32_t blocked = 0;
    for (auto &bb : *mf) {
      bool live =
          llvm::any_of(bb.successors(), [&](auto *s) { return in.lookup(s); });
      for (auto &mi : llvm::reverse(bb)) {
        auto *r = byMI.lookup(&mi);
        if (live || r)
          blocked |= unavailable.lookup(&mi);
        if (r)
          live = r->load || (live && !r->store);
      }
    }
    for (unsigned i = 0; i < homes.size(); ++i) {
      if (blocked & (1u << i))
        continue;
      const Home home = homes[i];
      for (auto &bb : *mf)
        if (in.lookup(&bb)) {
          bb.addLiveIn(slot.size == 8 ? home.full : home.low);
          bb.sortUniqueLiveIns();
        }
      for (const Ref &r : slot.refs) {
        auto &mi = *r.mi;
        auto &bb = *mi.getParent();
        const auto &dl = mi.getDebugLoc();
        MCRegister dest = r.width == 4 ? home.low : home.full;
        if (r.move && r.store) {
          auto src = mi.getOperand(r.fiOperand + 5).getReg();
          BuildMI(bb, mi, dl, tii->get(r.regOpcode), dest).addReg(src);
        } else if (r.store) {
          auto op =
              BuildMI(bb, mi, dl, tii->get(r.regOpcode), dest).addReg(dest);
          op.add(mi.getOperand(r.fiOperand + 5));
          for (unsigned j = mi.getNumExplicitOperands();
               j < mi.getNumOperands(); ++j)
            if (mi.getOperand(j).isReg() &&
                mi.getOperand(j).getReg() != registers.lookup("EFLAGS"))
              op.add(mi.getOperand(j));
        } else {
          MachineInstrBuilder bld(
              *mf, mf->CreateMachineInstr(tii->get(r.regOpcode), dl,
                                          /*NoImplicit=*/true));
          // Copy the operand list exactly, including caller-supplied implicit
          // defs of super-registers, kill flags, and dead architectural flags.
          for (int j = 0; j < int(mi.getNumOperands()); ++j) {
            if (j == r.fiOperand) {
              bld.addReg(dest);
              j += 4;
            } else
              bld.add(mi.getOperand(j));
          }
          bb.insert(mi, bld.getInstr());
        }
        mi.eraseFromParent();
      }
      mf->getFrameInfo().RemoveStackObject(slot.fi);
      return true;
    }
    return false;
  }

public:
  static char ID;
  SpillResidency() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override {
    return "Flow physical spill residency";
  }
  bool runOnMachineFunction(MachineFunction &fn) override {
    mf = &fn;
    tri = mf->getSubtarget().getRegisterInfo();
    tii = mf->getSubtarget().getInstrInfo();
    if (fn.getTarget().getTargetTriple().getArch() != Triple::x86_64 ||
        fn.getFrameInfo().hasStackMap() || fn.getFrameInfo().hasPatchPoint() ||
        fn.hasEHFunclets() || fn.hasEHScopes() ||
        fn.getFrameInfo().hasCalls() || !fn.getRegInfo().tracksLiveness() ||
        fn.empty())
      return false;
    std::map<int, Slot> slots;
    auto &frame = fn.getFrameInfo();
    for (int i = 0; i < frame.getObjectIndexEnd(); ++i)
      if (!frame.isDeadObjectIndex(i) && frame.isSpillSlotObjectIndex(i) &&
          !frame.isAliasedObjectIndex(i) && frame.getStackID(i) == 0 &&
          (frame.getObjectSize(i) == 4 || frame.getObjectSize(i) == 8))
        slots[i] = {i, int(frame.getObjectSize(i)), {}};
    if (slots.empty())
      return false;
    indexTarget();
    for (auto &bb : fn)
      for (auto &mi : bb) {
        if (mi.isCall() || mi.isInlineAsm() || mi.isEHLabel())
          return false;
        int seen = -1;
        for (int j = 0; j < int(mi.getNumOperands()); ++j) {
          const MachineOperand &mo = mi.getOperand(j);
          if (!mo.isFI())
            continue;
          int fi = mo.getIndex();
          if (!slots.count(fi))
            continue;
          Slot &s = slots[fi];
          Ref r;
          if (seen != -1) {
            s.valid = false;
            slots[seen].valid = false;
            continue;
          }
          seen = fi;
          if (!classify(mi, j, s.size, r)) {
            s.valid = false;
            continue;
          }
          s.refs.push_back(r);
        }
        // A reference through a derived address cannot be rewritten by
        // replacing this instruction's frame index. Keep the complete object in
        // memory.
        for (const auto *m : mi.memoperands()) {
          auto *f = dyn_cast_or_null<FixedStackPseudoSourceValue>(
              m->getPseudoValue());
          if (f && slots.count(f->getFrameIndex()) &&
              f->getFrameIndex() != seen)
            slots[f->getFrameIndex()].valid = false;
        }
      }
    bool changed = false;
    std::vector<Slot *> order;
    for (auto &[i, s] : slots)
      if (s.valid && !s.refs.empty()) {
        changed |= forwardAdjacentStore(s);
        order.push_back(&s);
      }
    llvm::stable_sort(order, [](Slot *a, Slot *b) {
      return a->refs.size() > b->refs.size();
    });
    computeUnavailable();
    for (auto *s : order)
      if (promote(*s)) {
        changed = true;
        computeUnavailable();
      }
    return changed;
  }
};
char SpillResidency::ID = 0;
RegisterPass<SpillResidency> reg("project-flow-residency",
                                 "Flow physical spill residency", false, false);
} // namespace
