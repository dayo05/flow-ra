// Price x86 physical-register choices after spill, COPY and ABI decisions.
#ifndef PROJECT_FLOW_ENCODING_COSTS_H
#define PROJECT_FLOW_ENCODING_COSTS_H

#include "AllocationHints.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Target/TargetMachine.h"
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

namespace llvm::project_flow {
class EncodingCosts {
public:
  enum class HotMode { Compares, LoopInstructions };

private:
  using Reg = llvm::Register;
  using Phys = llvm::MCRegister;
  using MI = llvm::MachineInstr;
  using BB = llvm::MachineBasicBlock;
  struct Site {
    const MI *mi;
    unsigned size;
    int target = -1;
    bool jcc = false, flagCompare = false;
    bool scoreInHotMode = false;
  };
  struct Block {
    unsigned first, last, alignment, maxPadding;
    double freq;
  };
  llvm::MachineFunction &mf;
  llvm::VirtRegMap &vrm;
  const llvm::TargetRegisterInfo &tri;
  const llvm::TargetInstrInfo &tii;
  std::unique_ptr<llvm::MCCodeEmitter> emitter;
  std::vector<Site> sites;
  std::vector<Block> blocks;
  llvm::DenseMap<const MI *, unsigned> positions;
  llvm::DenseMap<const BB *, unsigned> ordinals;

  EncodingCosts(llvm::MachineFunction &function, llvm::VirtRegMap &map)
      : mf(function), vrm(map), tri(*mf.getSubtarget().getRegisterInfo()),
        tii(*mf.getSubtarget().getInstrInfo()),
        emitter(mf.getTarget().getTarget().createMCCodeEmitter(
            *mf.getTarget().getMCInstrInfo(), mf.getContext())) {}

  Phys phys(const llvm::MachineOperand &op) const {
    Reg r = op.getReg();
    if (!r)
      return Phys();
    Phys p = r.isPhysical() ? r.asMCReg() : vrm.getPhys(r);
    return p && op.getSubReg() ? tri.getSubReg(p, op.getSubReg()) : p;
  }
  static bool gpr(llvm::StringRef name) {
    return name.starts_with("GR8") || name.starts_with("GR16") ||
           name.starts_with("GR32") || name.starts_with("GR64");
  }

  bool isHighByte(Phys reg) const {
    if (!reg)
      return false;
    llvm::StringRef name = tri.getName(reg);
    return name == "AH" || name == "BH" || name == "CH" || name == "DH";
  }

  // Conventional AVX2 opcodes with a one-to-one MI-to-MC lowering. Keep
  // pseudo, mask, gather, and variable operand forms outside this whitelist.
  static bool directVector(llvm::StringRef n) {
    return llvm::StringSwitch<bool>(n)
        .Cases({"VMOVQI2PQIrm", "VMOVDI2PDIrm", "VMOVDI2PDIrr", "VMOVPDI2DIrr"}, true)
        .Cases({"VMOVDQUrm", "VMOVDQUmr", "VMOVDQUYrm", "VMOVDQUYmr"}, true)
        .Cases({"VMOVUPSrm", "VMOVUPSmr", "VMOVUPSYrm", "VMOVUPSYmr"}, true)
        .Cases({"VPBROADCASTDrm", "VPBROADCASTDrr", "VPBROADCASTDYrm",
               "VPBROADCASTDYrr"}, true)
        .Cases({"VPBROADCASTQrm", "VPBROADCASTQrr", "VPBROADCASTQYrm",
               "VPBROADCASTQYrr"}, true)
        .Cases({"VPANDrr", "VPANDYrr", "VPORrr", "VPORYrr", "VPXORrr",
               "VPXORYrr"}, true)
        .Cases({"VPCMPEQDrr", "VPCMPEQDYrr", "VPEXTRBrri", "VPEXTRDrri"}, true)
        .Cases({"VPADDDrr", "VPADDDYrr", "VPSUBDrr", "VPSUBDYrr"}, true)
        .Cases({"VPMULLDrr", "VPMULLDYrr", "VPMULLDrm", "VPMULLDYrm"}, true)
        .Cases({"VPSHUFDri", "VPSHUFDYri", "VPBLENDDrri", "VPBLENDDYrri"}, true)
        .Cases({"VINSERTI128rr", "VINSERTI128rm", "VPINSRDrr", "VPINSRDrm"}, true)
        .Cases({"VPUNPCKLQDQrr", "VPUNPCKLQDQYrr"}, true)
        .Default(false);
  }

  // These common non-pseudo integer opcodes lower directly to their MC
  // counterparts. Unsupported operands or target pseudos invalidate the layout
  // estimate, rather than shifting all later branches by invented sizes.
  std::optional<unsigned> sizeOf(const MI &mi) const {
    llvm::StringRef n = tii.getName(mi.getOpcode());
    if (mi.isMetaInstruction() || mi.isImplicitDef() || mi.isKill())
      return 0;
    if (n == "RET" && mi.getOperand(0).isImm() && !mi.getOperand(0).getImm())
      return 1;
    if (n == "JCC_1" || n == "JMP_1")
      return 2;
    if (mi.isCopy()) {
      if (mi.getNumExplicitOperands() != 2)
        return std::nullopt;
      Phys a = phys(mi.getOperand(0)), b = phys(mi.getOperand(1));
      if (!a || !b || isHighByte(a) || isHighByte(b))
        return std::nullopt;
      if (a == b)
        return 0;
      auto *rc = tri.getMinimalPhysRegClass(a);
      if (!gpr(tri.getRegClassName(rc)) ||
          !gpr(tri.getRegClassName(tri.getMinimalPhysRegClass(b))))
        return std::nullopt;
      unsigned bits = tri.getRegSizeInBits(*rc).getFixedValue();
      auto requiresByteRex = [&](Phys r) {
        return tri.getEncodingValue(r) >= 4 &&
               llvm::StringRef(tri.getName(r)).ends_with("L");
      };
      bool byteRex = bits == 8 && (requiresByteRex(a) || requiresByteRex(b));
      return 2 + (bits == 16) +
             (bits == 64 || byteRex || tri.getEncodingValue(a) >= 8 ||
              tri.getEncodingValue(b) >= 8);
    }
    if (n == "MOV32ri64" || n == "MOV32r0") {
      Phys d = phys(mi.getOperand(0));
      if (!d)
        return std::nullopt;
      return (n == "MOV32ri64" ? 5 : 2) + (tri.getEncodingValue(d) >= 8);
    }
    if (n == "V_SET0" && mi.getNumExplicitOperands() == 1 &&
        mi.getOperand(0).isReg() && mf.getSubtarget().checkFeatures("+avx")) {
      Phys d = phys(mi.getOperand(0));
      if (!d || !llvm::StringRef(tri.getName(d)).starts_with("XMM") ||
          tri.getEncodingValue(d) >= 16)
        return std::nullopt;
      // vxorps/vpxor dst,dst,dst needs VEX3 if the ModRM r/m is extended.
      return 4 + (tri.getEncodingValue(d) >= 8);
    }
    // The MC lowering selects the special AL opcode for byte-immediate TEST,
    // CMP and arithmetic. For two-address ALU operations operand 0 is a def.
    bool accumulatorByte =
        llvm::StringSwitch<bool>(n)
            .Cases({"TEST8ri", "CMP8ri", "ADD8ri", "SUB8ri"}, true)
            .Cases({"OR8ri", "AND8ri", "XOR8ri", "ADC8ri", "SBB8ri"}, true)
            .Default(false);
    if (accumulatorByte && mi.getOperand(0).isReg()) {
      Phys d = phys(mi.getOperand(0));
      if (d && llvm::StringRef(tri.getName(d)) == "AL")
        return 2;
    }
    if (mi.isPseudo() || mi.isInlineAsm() || mi.isBundled() ||
        !(n.starts_with("ADD") || n.starts_with("SUB") ||
          n.starts_with("MOV") || n.starts_with("TEST") ||
          n.starts_with("CMP") || n.starts_with("LEA") ||
          n.starts_with("AND") || n.starts_with("XOR") || n.starts_with("OR") ||
          n.starts_with("IMUL") || n.starts_with("SHL") ||
          n.starts_with("SHR") || n.starts_with("SAR") ||
          n.starts_with("CMOV") || n.starts_with("INC") ||
          n.starts_with("DEC") || n.starts_with("NEG") ||
          n.starts_with("NOT") || n.starts_with("ROL") ||
          n.starts_with("ROR") || n.starts_with("SET") ||
          n.starts_with("JMP64") || directVector(n)))
      return std::nullopt;
    llvm::MCInst mc;
    mc.setOpcode(mi.getOpcode());
    for (const auto &op : mi.explicit_operands()) {
      if (op.isReg()) {
        Phys r = phys(op);
        if (!r && op.getReg())
          return std::nullopt;
        if (isHighByte(r))
          return std::nullopt; // Even a neutral REX disables the high bytes.
        mc.addOperand(llvm::MCOperand::createReg(r));
      } else if (op.isImm()) {
        mc.addOperand(llvm::MCOperand::createImm(op.getImm()));
      } else if (op.isJTI() || op.isCPI() || op.isGlobal()) {
        // A relocatable displacement uses a four-byte field on this target.
        mc.addOperand(llvm::MCOperand::createImm(0x10000));
      } else {
        return std::nullopt;
      }
    }
    llvm::SmallVector<char, 16> bytes;
    llvm::SmallVector<llvm::MCFixup, 2> fixups;
    emitter->encodeInstruction(mc, bytes, fixups, mf.getSubtarget());
    return bytes.size();
  }

  bool build(const llvm::MachineBlockFrequencyInfo &freq,
             const llvm::MachineLoopInfo *loops, HotMode hotMode) {
    unsigned i = 0;
    for (const BB &bb : mf)
      ordinals[&bb] = i++;
    for (const BB &bb : mf) {
      unsigned first = sites.size();
      bool inLoop = loops && loops->getLoopFor(&bb);
      for (const MI &mi : bb) {
        if (mi.isMetaInstruction() || mi.isBundled() || mi.isInlineAsm()) {
          if (mi.isBundled() || mi.isInlineAsm())
            return false;
          continue;
        }
        auto n = tii.getName(mi.getOpcode());
        const bool comparesFlags = n.starts_with("CMP") || n.starts_with("TEST");
        if (loops && hotMode == HotMode::Compares && !mi.isCopy()) {
          if (!comparesFlags || !inLoop)
            continue;
          auto next = std::next(mi.getIterator());
          while (next != bb.end() && next->isMetaInstruction())
            ++next;
          if (next == bb.end() || tii.getName(next->getOpcode()) != "JCC_1")
            continue;
        }
        auto size = sizeOf(mi);
        if (!size && !loops)
          return false;
        if (!size)
          continue;
        Site s{&mi, *size};
        s.flagCompare = comparesFlags;
        s.scoreInHotMode = inLoop && !mi.isCopy() &&
                           (hotMode == HotMode::LoopInstructions || comparesFlags);
        if (n == "JCC_1" || n == "JMP_1") {
          if (!mi.getOperand(0).isMBB())
            return false;
          s.target = ordinals.lookup(mi.getOperand(0).getMBB());
          s.jcc = n == "JCC_1";
          unsigned next = blocks.size() + 1;
          if (!s.jcc && first < sites.size() && sites.back().jcc &&
              sites.back().target == int(next)) {
            sites.back().target = s.target;
            s.target = -1;
            s.size = 0;
          } else if (!s.jcc && s.target == int(next)) {
            s.target = -1;
            s.size = 0;
          }
        }
        positions[&mi] = sites.size();
        sites.push_back(s);
      }
      blocks.push_back({first, unsigned(sites.size()),
                        unsigned(bb.getAlignment().value()),
                        bb.getMaxBytesForAlignment(),
                        freq.getBlockFreqRelativeToEntryBlock(&bb)});
    }
    return true;
  }

  struct Cost {
    double front = 0, bytes = 0, crossings = 0;
    llvm::BitVector branchBoundaries;
  };
  Cost cost(bool useHotMode) const {
    Cost score;
    if (useHotMode) {
      for (const Block &b : blocks)
        for (unsigned j = b.first; j < b.last; ++j)
          if (sites[j].scoreInHotMode)
            score.bytes += b.freq * sites[j].size;
      return score;
    }
    // Entry address is unknown before linking. Enumerate all residues possible
    // under the unchanged function alignment within a 32-byte fetch window.
    unsigned stride = std::min<uint64_t>(mf.getAlignment().value(), 32);
    score.branchBoundaries.resize(sites.size() * (32 / stride));
    for (unsigned entry = 0; entry < 32; entry += stride) {
      llvm::SmallVector<unsigned, 64> widths, starts(blocks.size()),
          ends(blocks.size());
      for (const Site &s : sites)
        widths.push_back(s.size);
      bool relaxed;
      do {
        relaxed = false;
        unsigned off = entry;
        for (unsigned i = 0; i < blocks.size(); ++i) {
          const Block &b = blocks[i];
          unsigned pad = (-off) & (b.alignment - 1);
          if (!b.maxPadding || pad <= b.maxPadding)
            off += pad;
          starts[i] = off;
          for (unsigned j = b.first; j < b.last; ++j)
            off += widths[j];
          ends[i] = off;
        }
        for (unsigned i = 0; i < blocks.size(); ++i) {
          unsigned off = starts[i];
          for (unsigned j = blocks[i].first; j < blocks[i].last; ++j) {
            const auto &s = sites[j];
            off += widths[j];
            if (s.target < 0 || widths[j] != 2)
              continue;
            auto dist = int64_t(starts[s.target]) - int64_t(off);
            if (dist < -128 || dist > 127) {
              widths[j] = s.jcc ? 6 : 5;
              relaxed = true;
            }
          }
        }
      } while (relaxed);
      for (unsigned i = 0; i < blocks.size(); ++i) {
        unsigned off = starts[i], prev = off;
        bool prevFlags = false;
        const Block &b = blocks[i];
        for (unsigned j = b.first; j < b.last; ++j) {
          const auto &s = sites[j];
          if (!widths[j])
            continue;
          if (s.mi->isBranch()) {
            unsigned begin = s.jcc && prevFlags ? prev : off;
            // The fused compare/branch must neither straddle nor end at
            // a 32-byte boundary for Intel's JCC fetch restriction.
            if (begin / 32 != (off + widths[j]) / 32) {
              score.crossings += b.freq;
              score.branchBoundaries.set(entry / stride * sites.size() + j);
            }
          }
          prev = off;
          prevFlags = s.flagCompare;
          off += widths[j];
        }
        if (ends[i] > starts[i])
          score.front += b.freq * ((ends[i] - 1) / 32 - starts[i] / 32 + 1);
        score.bytes += b.freq * (ends[i] - starts[i]);
      }
    }
    score.front += score.crossings;
    return score;
  }

public:
  struct Result {
    unsigned modeled = 0, recolored = 0, branchChanges = 0;
  };
  static Result run(llvm::MachineFunction &mf, llvm::VirtRegMap &vrm,
                    llvm::LiveIntervals &lis, llvm::LiveRegMatrix &matrix,
                    llvm::RegisterClassInfo &classes,
                    const llvm::MachineBlockFrequencyInfo &freq,
                    const llvm::MachineLoopInfo *loops = nullptr,
                    HotMode hotMode = HotMode::Compares) {
    Result result;
    if (mf.empty() ||
        mf.getTarget().getTargetTriple().getArch() != llvm::Triple::x86_64 ||
        (!loops && (mf.getFrameInfo().hasStackObjects() || mf.getFrameInfo().hasCalls())) ||
        mf.getFunction().hasFnAttribute(llvm::Attribute::Naked) ||
        mf.getSubtarget().getFrameLowering()->hasFP(mf))
      return result;
    auto &mri = mf.getRegInfo();
    // Frame setup and shrink wrapping can move branches after RA. Restrict
    // estimates to leaf functions with no callee-save prologue to predict.
    for (auto *r = mf.getSubtarget().getRegisterInfo()->getCalleeSavedRegs(&mf);
         r && *r; ++r)
      if (!loops && (matrix.isPhysRegUsed(*r) || mri.isPhysRegModified(*r)))
        return result;
    EncodingCosts model(mf, vrm);
    if (!model.emitter || !model.build(freq, loops, hotMode))
      return result;
    result.modeled = 1;
    Cost current = model.cost(loops);
    // Budget site evaluations, so speculative recoloring cannot make layout
    // simulation quadratic in the size of a large function. Exhaustion leaves
    // the remaining, already legal, assignments in place.
    unsigned residues = 32 / std::min<uint64_t>(mf.getAlignment().value(), 32);
    unsigned trialsLeft =
        262144 / std::max<size_t>(1, model.sites.size() * residues);
    const auto copiesModeled = [&](Reg v) {
      return llvm::none_of(mri.reg_nodbg_instructions(v), [&](const MI &mi) {
        return mi.isCopy() && !model.positions.count(&mi);
      });
    };
    for (unsigned i = 0; i < mri.getNumVirtRegs(); ++i) {
      Reg v = Reg::index2VirtReg(i);
      if (!trialsLeft)
        break;
      if (!vrm.hasPhys(v) || !lis.hasInterval(v))
        continue;
      auto *rc = mri.getRegClass(v);
      if (!gpr(model.tri.getRegClassName(rc)) || (loops && !copiesModeled(v)))
        continue;
      Phys old = vrm.getPhys(v), best = old;
      llvm::SmallVector<std::pair<unsigned, unsigned>, 12> uses;
      for (const MI &mi : mri.reg_nodbg_instructions(v)) {
        auto it = model.positions.find(&mi);
        if (it != model.positions.end())
          uses.emplace_back(it->second, model.sites[it->second].size);
      }
      if (uses.empty())
        continue;
      // Only consider ranges that can change the size of a scored instruction.
      if (loops && llvm::none_of(uses, [&](auto use) {
            return model.sites[use.first].scoreInHotMode;
          }))
        continue;
      auto &li = lis.getInterval(v);
      const Phys oldSaved = classes.getLastCalleeSavedAlias(old);
      matrix.unassign(li);
      auto order = classes.getOrder(rc);
      llvm::SmallVector<llvm::MCPhysReg, 16> hints;
      bool fixed =
          llvm::project_flow::collectAllocationHints(model.tri, v, order, hints, mf, &vrm, &matrix);
      Cost bestCost = current;
      llvm::LiveInterval *bestPeer = nullptr;
      for (Phys p : order) {
        if (!trialsLeft)
          break;
        const Phys newSaved = classes.getLastCalleeSavedAlias(p);
        if (p == old || (!loops && newSaved) ||
            (fixed && !llvm::is_contained(hints, p)))
          continue;
        llvm::LiveInterval *peer = nullptr;
        auto touched = uses;
        auto kind = matrix.checkInterference(li, p);
        if (kind == llvm::LiveRegMatrix::IK_VirtReg) {
          // Try a single reciprocal exchange when the compact registers are
          // occupied. Arbitrary evictions would change the spill decisions.
          llvm::SmallPtrSet<const llvm::LiveInterval *, 4> conflicts;
          for (auto unit : model.tri.regunits(p))
            for (auto *other : matrix.query(li, unit).interferingVRegs())
              conflicts.insert(other);
          if (conflicts.size() != 1)
            continue;
          Reg w = (*conflicts.begin())->reg();
          if (vrm.getPhys(w) != p)
            continue; // No partial-alias exchange.
          auto *peerClass = mri.getRegClass(w);
          auto peerOrder = classes.getOrder(peerClass);
          if (!gpr(model.tri.getRegClassName(peerClass)) ||
              (loops && !copiesModeled(w)) ||
              !llvm::is_contained(peerOrder, old))
            continue;
          peer = &lis.getInterval(w);
          matrix.unassign(*peer);
          llvm::SmallVector<llvm::MCPhysReg, 16> peerHints;
          bool peerFixed = llvm::project_flow::collectAllocationHints(model.tri, 
              w, peerOrder, peerHints, mf, &vrm, &matrix);
          if ((peerFixed && !llvm::is_contained(peerHints, old)) ||
              matrix.checkInterference(*peer, old) !=
                  llvm::LiveRegMatrix::IK_Free ||
              matrix.checkInterference(li, p) != llvm::LiveRegMatrix::IK_Free) {
            matrix.assign(*peer, p);
            continue;
          }
          for (const MI &mi : mri.reg_nodbg_instructions(w)) {
            auto it = model.positions.find(&mi);
            if (it != model.positions.end())
              touched.emplace_back(it->second, model.sites[it->second].size);
          }
          llvm::sort(touched);
          touched.erase(std::unique(touched.begin(), touched.end()),
                        touched.end());
        } else if (kind != llvm::LiveRegMatrix::IK_Free) {
          continue;
        }
        if (loops && !peer && (oldSaved || newSaved))
          continue; // Keep the already selected set of callee-saved registers.
        matrix.assign(li, p);
        if (peer) {
          if (matrix.checkInterference(*peer, old) !=
              llvm::LiveRegMatrix::IK_Free) {
            matrix.unassign(li);
            matrix.assign(*peer, p);
            continue;
          }
          matrix.assign(*peer, old);
        }
        bool valid = true, changed = false;
        for (auto [j, base] : touched) {
          auto &site = model.sites[j];
          auto size = model.sizeOf(*site.mi);
          if (!size || (site.mi->isCopy() && ((base == 0) != (*size == 0)))) {
            valid = false;
            break;
          }
          changed |= *size != base;
          site.size = *size;
        }
        if (valid && changed) {
          --trialsLeft;
          Cost c = model.cost(loops);
          // Later placement can change estimated offsets. Protect the
          // weighted byte count and branch crossings in each accepted trial.
          // Preserve every branch/entry pair that already fits. Recoloring
          // has to remove a predicted boundary crossing, even when the same
          // block also becomes shorter.
          const bool better = loops
              ? c.bytes < bestCost.bytes
              : c.front < current.front && c.bytes <= current.bytes &&
                    c.crossings < current.crossings &&
                    !c.branchBoundaries.test(current.branchBoundaries) &&
                    std::tie(c.front, c.bytes) <
                        std::tie(bestCost.front, bestCost.bytes);
          if (better) {
            best = p;
            bestPeer = peer;
            bestCost = c;
          }
        }
        for (auto [j, base] : touched)
          model.sites[j].size = base;
        if (peer)
          matrix.unassign(*peer);
        matrix.unassign(li);
        if (peer)
          matrix.assign(*peer, p);
      }
      if (bestPeer)
        matrix.unassign(*bestPeer);
      matrix.assign(li, best);
      if (bestPeer)
        matrix.assign(*bestPeer, old);
      if (best == old)
        continue;
      result.recolored += bestPeer ? 2 : 1;
      result.branchChanges += bestCost.crossings != current.crossings;
      current = bestCost;
      for (auto [j, base] : uses)
        model.sites[j].size = *model.sizeOf(*model.sites[j].mi);
      if (bestPeer) {
        for (const MI &mi : mri.reg_nodbg_instructions(bestPeer->reg())) {
          auto it = model.positions.find(&mi);
          if (it != model.positions.end())
            model.sites[it->second].size = *model.sizeOf(mi);
        }
      }
    }
    return result;
  }
};
} // namespace llvm::project_flow
#endif
