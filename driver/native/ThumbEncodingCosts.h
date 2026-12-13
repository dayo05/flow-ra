// Thumb-2 placement cost for intervals already assigned by Flow. The target
// still decides final encodings after frame layout and machine scheduling.
#ifndef PROJECT_FLOW_THUMB_ENCODING_COSTS_H
#define PROJECT_FLOW_THUMB_ENCODING_COSTS_H

#include "AllocationHints.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/Support/MathExtras.h"
#include <array>
#include <tuple>
#include <vector>

namespace llvm::project_flow {
// True when the instruction has a 16-bit form whose availability depends on
// every explicit register operand living in r0-r7. This mirrors the opcode set
// the post-assignment pricing pass understands, so the residency flow can tell
// which values actually profit from the narrow register tier.
inline bool thumbNarrowInterested(const MachineInstr &mi,
                                  const TargetInstrInfo &tii) {
  if (mi.isMetaInstruction() || mi.isBundled() || tii.isPredicated(mi))
    return false;
  if (mi.isFullCopy())
    return true;
  StringRef op = tii.getName(mi.getOpcode());
  return StringSwitch<bool>(op)
      .Cases({"t2LDRi12", "t2STRi12", "t2LDRHi12", "t2STRHi12", "t2LDRBi12",
              "t2STRBi12"}, true)
      // Register-offset and imm8 forms carry the same 16-bit tiers. Leaving
      // them out made indexed byte/word loops look free: the swap search saw no
      // reason to move their base or index register into r0-r7.
      .Cases({"t2LDRs", "t2STRs", "t2LDRHs", "t2STRHs", "t2LDRBs", "t2STRBs"},
             true)
      .Cases({"t2LDRi8", "t2STRi8", "t2LDRHi8", "t2STRHi8", "t2LDRBi8",
              "t2STRBi8"}, true)
      .Case("t2CMPri", true)
      .Cases({"t2ADDri", "t2SUBri", "t2ADDSri", "t2SUBSri"}, true)
      .Cases({"t2LSLri", "t2LSRri", "t2ASRri", "t2MOVi", "t2MOVi16"}, true)
      .Cases({"t2ADDrr", "t2SUBrr", "t2MUL", "t2EORrr", "t2ORRrr", "t2ANDrr",
              "t2BICrr"}, true)
      .Default(false);
}

class ThumbEncodingCosts {
public:
  struct Result { unsigned swaps = 0, saved = 0; };

private:
  // A term contributes one halfword if its narrow form is unavailable.
  // For a full register COPY, a coalesced move costs zero halfwords.
  enum Kind { Ignore, Copy, Low, Add, Tied, TieFirst, HighAdd, LowTiedPair };
  struct Term {
    Kind kind;
    SmallVector<Register, 3> regs;
    double frequency;
  };
  MachineFunction &mf;
  VirtRegMap &vrm;
  LiveIntervals &lis;
  LiveRegMatrix &matrix;
  RegisterClassInfo &classes;
  MachineRegisterInfo &mri;
  const TargetRegisterInfo &tri;
  const TargetInstrInfo &tii;
  const MachineBlockFrequencyInfo *frequencies;
  bool priceImmediates;
  const MachineLoopInfo &loops;
  unsigned immediateDepth;

  // Architectural register numbers are used only for Thumb encoding costs.
  // All allocation, alias and liveness queries use LLVM register IDs.
  static constexpr int Unknown = 15;

  std::array<MCRegister, 15> phys{};
  std::vector<int> physNumber, color;
  MCRegister flags;
  std::array<int, 15> users{};
  std::array<bool, 15> preserved{}, fixedSave{};
  std::vector<unsigned> allowed;
  std::vector<SmallVector<unsigned, 4>> uses;
  std::vector<Term> terms;
  // Number of calls each value lives across. Moving such a value into r0-r7
  // buys a 16-bit encoding but forces a store/load around every call, which
  // the byte model alone cannot see. The count is the evidence the swap test
  // needs to reject that trade.
  std::vector<double> callCrossings;
  Result result;
  bool shortStack;
  bool allowLowLoopCarried;

  ThumbEncodingCosts(MachineFunction &f, VirtRegMap &v, LiveIntervals &l,
                     LiveRegMatrix &m, RegisterClassInfo &c,
                     const MachineBlockFrequencyInfo *bf, bool immediates,
                     const MachineLoopInfo &li, unsigned depth,
                     bool lowLoopCarried)
      : mf(f), vrm(v), lis(l), matrix(m), classes(c), mri(f.getRegInfo()),
        tri(*f.getSubtarget().getRegisterInfo()), tii(*f.getSubtarget().getInstrInfo()), frequencies(bf),
        priceImmediates(immediates), loops(li), immediateDepth(depth),
        allowLowLoopCarried(lowLoopCarried),
        physNumber(tri.getNumRegs(), Unknown), color(mri.getNumVirtRegs(), Unknown),
        allowed(color.size(), 0), uses(color.size()), callCrossings(color.size(), 0.0) {
    auto &frame = mf.getFrameInfo();
    const auto *lowering = mf.getSubtarget().getFrameLowering();
    // PEI may still add callee saves, padding, or choose a frame pointer.
    shortStack = !frame.hasVarSizedObjects() && !lowering->hasFP(mf) &&
                 frame.estimateStackSize(mf) + 64 <= 1020;
    for (unsigned p = 1; p < tri.getNumRegs(); ++p) {
      StringRef name = tri.getName(p);
      unsigned n = 0;
      if (name == "CPSR")
        flags = p;
      if (name == "LR")
        n = 14;
      else if (!name.consume_front("R") || name.getAsInteger(10, n) || n > 12)
        continue;
      phys[n] = p;
      physNumber[p] = n;
      fixedSave[n] = mri.isPhysRegModified(p);
      // A leaf's use of LR as a temporary can require saving the return address.
      preserved[n] = n == 14;
      for (const MCPhysReg *csr = tri.getCalleeSavedRegs(&mf); csr && *csr; ++csr)
        preserved[n] |= tri.regsOverlap(p, *csr);
    }
  }

  int number(Register r) const {
    if (r.isVirtual())
      return color[r.virtRegIndex()];
    return physNumber[r.id()];
  }

  unsigned wide(const Term &t) const {
    int d = number(t.regs[0]);
    if (t.kind == Copy)
      return d != number(t.regs[1]);
    bool low = llvm::all_of(t.regs, [&](Register r) { return number(r) < 8; });
    if (t.kind == Low)
      return !low;
    bool first = d == number(t.regs[1]);
    if (t.kind == LowTiedPair)
      return !(low && first);
    bool tied = first || d == number(t.regs[2]);
    if (t.kind == Add)
      return !(low || tied);
    if (t.kind == HighAdd)
      return !tied;
    return !(low && (t.kind == TieFirst ? first : tied));
  }

  void addTerm(Kind kind, const MachineInstr &mi, unsigned regCount) {
    Term term{kind, {}, frequencies ? frequencies->getBlockFreqRelativeToEntryBlock(mi.getParent()) : 1.0};
    bool movable = false;
    for (unsigned i = 0; i < regCount; ++i) {
      const MachineOperand &op = mi.getOperand(i);
      if (!op.isReg() || !op.getReg() || op.getSubReg() ||
          number(op.getReg()) == Unknown)
        return;
      term.regs.push_back(op.getReg());
      movable |= op.getReg().isVirtual();
    }
    if (!movable)
      return;
    for (Register r : term.regs)
      if (r.isVirtual())
        uses[r.virtRegIndex()].push_back(terms.size());
    terms.push_back(std::move(term));
  }

  void collectTerms() {
    for (const auto &bb : mf)
      for (const auto &mi : bb) {
        if (mi.isMetaInstruction() || mi.isBundled() || tii.isPredicated(mi))
          continue;
        if (mi.isFullCopy()) {
          addTerm(Copy, mi, 2);
          continue;
        }
        StringRef op = tii.getName(mi.getOpcode());
        const bool priceImmediate = !immediateDepth || loops.getLoopDepth(&bb) >= immediateDepth;
        // Register-offset accesses: the 16-bit form needs Rt, Rn and Rm all in
        // r0-r7 with no shift. This is the shape pointer walks compile to, so
        // omitting it exempted the hottest address arithmetic in the program.
        int indexScale = StringSwitch<int>(op)
                             .Cases({"t2LDRs", "t2STRs"}, 4)
                             .Cases({"t2LDRHs", "t2STRHs"}, 2)
                             .Cases({"t2LDRBs", "t2STRBs"}, 1)
                             .Default(0);
        if (indexScale) {
          if (mi.getNumExplicitOperands() >= 4 && mi.getOperand(3).isImm() &&
              mi.getOperand(3).getImm() == 0)
            addTerm(Low, mi, 3);
          continue;
        }
        // Imm8 forms widen once the offset leaves the 5-bit scaled range. Below
        // that the only remaining requirement is a low base register.
        int imm8Scale = StringSwitch<int>(op)
                            .Cases({"t2LDRi8", "t2STRi8"}, 4)
                            .Cases({"t2LDRHi8", "t2STRHi8"}, 2)
                            .Cases({"t2LDRBi8", "t2STRBi8"}, 1)
                            .Default(0);
        if (imm8Scale) {
          const auto &offset = mi.getOperand(2);
          if (offset.isImm() && offset.getImm() >= 0 && offset.getImm() <= 31 * imm8Scale)
            addTerm(Low, mi, 2);
          continue;
        }
        int scale = StringSwitch<int>(op)
                        .Cases({"t2LDRi12", "t2STRi12"}, 4)
                        .Cases({"t2LDRHi12", "t2STRHi12"}, 2)
                        .Cases({"t2LDRBi12", "t2STRBi12"}, 1)
                        .Default(0);
        if (scale) {
          auto &base = mi.getOperand(1);
          auto &offset = mi.getOperand(2);
          if (!offset.isImm() || offset.getImm() < 0 || offset.getImm() % scale)
            continue;
          if (base.isFI()) {
            if (scale == 4 && shortStack && offset.getImm() == 0 &&
                base.getIndex() >= 0 && mf.getFrameInfo().isSpillSlotObjectIndex(base.getIndex()))
              addTerm(Low, mi, 1);
          } else if (base.isReg() && base.getReg().isPhysical() &&
                     StringRef(tri.getName(base.getReg())) == "SP") {
            if (scale == 4 && offset.getImm() <= 1020)
              addTerm(Low, mi, 1);
          } else if (offset.getImm() <= 31 * scale) {
            addTerm(Low, mi, 2);
          }
          continue;
        }
        if (frequencies && op == "t2CMPri" && mi.getOperand(1).isImm() &&
            isUInt<8>(mi.getOperand(1).getImm())) {
          addTerm(Low, mi, 1);
          continue;
        }
        if (priceImmediate && priceImmediates && flags &&
            (op == "t2ADDri" || op == "t2SUBri" || op == "t2ADDSri" || op == "t2SUBSri")) {
          const auto &imm = mi.getOperand(2);
          if (!imm.isImm() || !isUInt<8>(imm.getImm()))
            continue;
          // See Thumb2SizeReduction's forms with a 3-bit immediate and two
          // low registers, or an 8-bit immediate with a tied destination.
          if (!mi.modifiesRegister(flags, &tri) &&
              llvm::any_of(tri.regunits(flags), [&](MCRegUnit unit) {
                return lis.getRegUnit(unit).liveAt(lis.getInstructionIndex(mi).getRegSlot());
              }))
            continue;
          addTerm(isUInt<3>(imm.getImm()) ? Low : LowTiedPair, mi, 2);
          continue;
        }
        if (frequencies && flags && !mi.modifiesRegister(flags, &tri)) {
          const bool shift = op == "t2LSLri" || op == "t2LSRri" || op == "t2ASRri";
          const bool move = op == "t2MOVi" || op == "t2MOVi16";
          if (shift || move) {
            if (!priceImmediate && move)
              continue;
            const auto &imm = mi.getOperand(shift ? 2 : 1);
            if (!imm.isImm() || (shift ? !isUInt<5>(imm.getImm()) : !isUInt<8>(imm.getImm())))
              continue;
            if (llvm::none_of(tri.regunits(flags), [&](MCRegUnit unit) {
                  return lis.getRegUnit(unit).liveAt(lis.getInstructionIndex(mi).getRegSlot());
                }))
              addTerm(Low, mi, shift ? 2 : 1);
            continue;
          }
        }
        Kind kind = StringSwitch<Kind>(op)
                        .Case("t2ADDrr", Add)
                        .Case("t2SUBrr", Low)
                        .Cases({"t2MUL", "t2EORrr", "t2ORRrr", "t2ANDrr"}, Tied)
                        .Case("t2BICrr", TieFirst)
                        .Default(Ignore);
        if (kind == Ignore || !flags || mi.modifiesRegister(flags, &tri))
          continue;
        // Narrow arithmetic normally sets flags. ADD also has a two-address
        // encoding that leaves them unchanged.
        SlotIndex def = lis.getInstructionIndex(mi).getRegSlot();
        bool flagsLive = llvm::any_of(tri.regunits(flags), [&](MCRegUnit u) {
          return lis.getRegUnit(u).liveAt(def);
        });
        if (flagsLive && kind != Add)
          continue;
        addTerm(flagsLive ? HighAdd : kind, mi, 3);
      }
  }

  void collectRegisters() {
    BitVector pinned(color.size());
    for (unsigned i = 0; i < color.size(); ++i) {
      Register v = Register::index2VirtReg(i);
      // A target-specific hint can constrain its partner's assignment too.
      const auto &hints = mri.getRegAllocationHints(v);
      if (hints && hints->first) {
        pinned.set(i);
        for (Register peer : hints->second)
          if (peer.isVirtual())
            pinned.set(peer.virtRegIndex());
      }
      if (!vrm.hasPhys(v))
        continue;
      int n = physNumber[vrm.getPhys(v)];
      if (n == Unknown)
        continue;
      color[i] = n;
      ++users[n];
      if (!lis.hasInterval(v) || lis.getInterval(v).empty())
        continue;
      const LiveInterval &range = lis.getInterval(v);
      for (const auto &bb : mf)
        for (const auto &mi : bb) {
          if (!mi.isCall() || mi.isInlineAsm())
            continue;
          const SlotIndex at = lis.getInstructionIndex(mi);
          if (!at.isValid() || !range.liveAt(at.getRegSlot()))
            continue;
          callCrossings[i] +=
              frequencies ? frequencies->getBlockFreqRelativeToEntryBlock(&bb) : 1.0;
        }
      for (const MachineOperand &operand : mri.reg_nodbg_operands(v)) {
        const auto &mi = *operand.getParent();
        if (mi.isInlineAsm() || mi.isBundled())
          pinned.set(i);
        if (operand.isTied()) {
          Register peer = mi.getOperand(mi.findTiedOperandIdx(operand.getOperandNo())).getReg();
          if (peer != v) {
            pinned.set(i);
            if (peer.isVirtual())
              pinned.set(peer.virtRegIndex());
          }
        }
        // Keep coalesced ABI argument/return copies pinned as in the original
        // straight-line algorithm. Other copies enter the cost function.
        if (mi.isFullCopy()) {
          Register a = mi.getOperand(0).getReg(), b = mi.getOperand(1).getReg();
          if ((a.isPhysical() && a == vrm.getPhys(v)) ||
              (b.isPhysical() && b == vrm.getPhys(v)))
            pinned.set(i);
        }
      }
    }
    for (unsigned i = 0; i < color.size(); ++i) {
      Register v = Register::index2VirtReg(i);
      if (color[i] == Unknown || pinned.test(i) || !lis.hasInterval(v) ||
          lis.getInterval(v).empty() || lis.getInterval(v).hasSubRanges())
        continue;
      auto order = classes.getOrder(mri.getRegClass(v));
      SmallVector<MCPhysReg, 8> hints;
      if (llvm::project_flow::collectAllocationHints(tri, v, order, hints, mf, &vrm, &matrix))
        continue;
      for (MCRegister p : order) {
        int n = physNumber[p];
        if (n != Unknown && !mri.isReserved(p))
          allowed[i] |= 1u << n;
      }
    }
  }

  bool saveNeeded(int n, int count) const {
    return preserved[n] && (count > 0 || fixedSave[n]);
  }

  bool trySwap(ArrayRef<unsigned> component, int a, int b) {
    SmallVector<unsigned, 32> touched;
    int aCount = users[a], bCount = users[b];
    for (unsigned i : component) {
      int dest = color[i] == a ? b : a;
      if (!(allowed[i] & (1u << dest)))
        return false;
      int delta = dest == a ? 1 : -1;
      aCount += delta;
      bCount -= delta;
      llvm::append_range(touched, uses[i]);
    }
    if (touched.empty())
      return false;
    if (saveNeeded(a, aCount) + saveNeeded(b, bCount) >
        saveNeeded(a, users[a]) + saveNeeded(b, users[b]))
      return false;
    // Do not introduce a wide register save where a narrow PUSH/POP sufficed.
    bool highBefore = false, highAfter = false;
    for (int n = 8; n <= 11; ++n) {
      highBefore |= saveNeeded(n, users[n]);
      highAfter |= saveNeeded(n, n == a ? aCount : n == b ? bCount : users[n]);
    }
    if (highAfter && !highBefore)
      return false;
    // r0-r7 is also the tier the allocator needs as short-lived scratch. A
    // value that stays live across blocks takes that scratch away from the
    // surrounding code, which then spills -- a cost this byte model cannot see.
    // Multi-block values therefore stay out of the low tier.
    //
    // The same applies to a single-block value that survives a call: r0-r3 and
    // r12 are caller-saved, so the low tier would write it to the stack around
    // every call. A register move is cheap; a store plus reload is not, and the
    // halfword count alone cannot express that difference.
    for (unsigned i : component) {
      const int source = color[i];
      const int dest = source == a ? b : a;
      if (!(source >= 8 && dest < 8))
        continue;
      if (callCrossings[i] > 0.0)
        return false;
      auto &interval = lis.getInterval(Register::index2VirtReg(i));
      if (interval.empty() || interval.hasSubRanges())
        return false;
      // A value that spans several blocks must keep a register through the
      // whole loop; handing it the low tier is the point of a loop-carried
      // value, not a defect. `AllowLowLoopCarried` controls whether the byte
      // model may still make that trade.
      if (!allowLowLoopCarried && !lis.intervalIsInOneMBB(interval))
        return false;
    }
    llvm::sort(touched);
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    auto cost = [&]() {
      int total = 0;
      double weighted = 0, copies = 0;
      for (unsigned idx : touched) {
        const auto &term = terms[idx];
        const unsigned value = wide(term);
        total += value;
        weighted += value * term.frequency;
        if (term.kind == Copy)
          copies += value * term.frequency;
      }
      return std::make_tuple(total, weighted, copies);
    };
    auto flip = [&]() {
      for (unsigned i : component)
        color[i] = color[i] == a ? b : a;
    };
    const auto [oldBytes, oldFetch, oldCopies] = cost();
    flip();
    const auto [newBytes, newFetch, newCopies] = cost();
    if (newBytes > oldBytes || newFetch >= oldFetch || newCopies > oldCopies) {
      flip();
      return false;
    }

    // All participants must be released together: checking a destination
    // against the old component would reject every multi-interval exchange.
    auto interval = [&](unsigned i) -> LiveInterval & {
      return lis.getInterval(Register::index2VirtReg(i));
    };
    for (unsigned i : component)
      matrix.unassign(interval(i));
    unsigned installed = 0;
    for (unsigned i : component) {
      auto &li = interval(i);
      MCRegister dest = phys[color[i]];
      if (matrix.checkInterference(li, dest) != LiveRegMatrix::IK_Free)
        break;
      matrix.assign(li, dest);
      ++installed;
    }
    if (installed != component.size()) {
      for (unsigned i : component.take_front(installed))
        matrix.unassign(interval(i));
      flip();
      for (unsigned i : component)
        matrix.assign(interval(i), phys[color[i]]);
      return false;
    }
    users[a] = aCount;
    users[b] = bCount;
    ++result.swaps;
    result.saved += 2 * (oldBytes - newBytes);
    return true;
  }

  bool improvePair(int a, int b) {
    BitVector seen(color.size());
    bool changed = false;
    for (unsigned i = 0; i < color.size(); ++i) {
      if (seen.test(i) || (color[i] != a && color[i] != b) || !allowed[i])
        continue;
      SmallVector<unsigned, 16> component{i};
      seen.set(i);
      bool movable = true;
      for (size_t pos = 0; pos < component.size(); ++pos) {
        unsigned member = component[pos];
        int dest = color[member] == a ? b : a;
        if (!(allowed[member] & (1u << dest)))
          movable = false;
        auto &li = lis.getInterval(Register::index2VirtReg(member));
        // Walk the two-color interference component, including intervals
        // crossing blocks. Aliased non-GPR occupants cannot participate.
        for (MCRegUnit unit : tri.regunits(phys[dest]))
          for (const auto *conflict : matrix.query(li, unit).interferingVRegs()) {
            unsigned peer = conflict->reg().virtRegIndex();
            if (color[peer] != dest || !allowed[peer]) {
              movable = false;
              continue;
            }
            if (!seen.test(peer)) {
              seen.set(peer);
              component.push_back(peer);
            }
          }
      }
      if (movable)
        changed |= trySwap(component, a, b);
    }
    return changed;
  }

public:
  static Result run(MachineFunction &mf, VirtRegMap &vrm, LiveIntervals &lis,
                    LiveRegMatrix &matrix, RegisterClassInfo &classes,
                    const MachineBlockFrequencyInfo *frequencies,
                    bool priceImmediates, const MachineLoopInfo &loops,
                    unsigned immediateDepth, bool lowLoopCarried) {
    ThumbEncodingCosts model(mf, vrm, lis, matrix, classes, frequencies, priceImmediates,
                             loops, immediateDepth, lowLoopCarried);
    model.collectRegisters();
    model.collectTerms();
    if (model.terms.empty())
      return {};
    // Every accepted swap reduces estimated fetch cost. Bound full sweeps to
    // keep compilation predictable on large functions.
    for (unsigned sweep = 0; sweep < 8; ++sweep) {
      bool changed = false;
      for (int a = 0; a < 14; ++a)
        for (int b = a + 1; b <= 14; ++b)
          if (model.phys[a] && model.phys[b] &&
              (model.users[a] || model.users[b]))
            changed |= model.improvePair(a, b);
      if (!changed)
        break;
    }
    return model.result;
  }
};
} // namespace llvm::project_flow

#endif
