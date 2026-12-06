// Price register-to-register transfers into a loop header before assignment.
#ifndef PROJECT_FLOW_LOOP_EDGE_COSTS_H
#define PROJECT_FLOW_LOOP_EDGE_COSTS_H
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineLoopInfo.h"

namespace llvm::project_flow {
class LoopEdgeCosts {
  struct Edge {
    SmallVector<std::pair<Register, Register>, 4> copies;
    double frequency;
    bool removableJump;
  };
  SmallVector<Edge, 4> edges;
  DenseMap<Register, SmallVector<unsigned, 2>> incident;

public:
  void build(MachineFunction &mf, MachineLoopInfo &loops, LiveIntervals &lis,
             MachineBlockFrequencyInfo &frequencies) {
    edges.clear();
    incident.clear();
    for (MachineBasicBlock &bb : mf) {
      auto *loop = loops.getLoopFor(&bb);
      while (loop && !loop->isLoopLatch(&bb))
        loop = loop->getParentLoop();
      if (!loop)
        continue;
      auto *header = loop->getHeader();
      // A copy-only block on the taken edge may become a direct conditional
      // branch to the header. A latch doing actual work still needs its branch.
      bool jump = bb.succ_size() == 1 && bb.pred_size() == 1 && &bb != header &&
                  (*bb.pred_begin())->succ_size() > 1 &&
                  loop->contains(*bb.pred_begin()) && !bb.isLayoutSuccessor(header) &&
                  !bb.isEHPad() && !bb.hasAddressTaken() && !bb.hasLabelMustBeEmitted();
      bool explicitJump = false;
      Edge edge{{}, frequencies.getBlockFreqRelativeToEntryBlock(&bb), false};
      SmallSet<Register, 8> registers;
      for (const auto &mi : bb) {
        if (mi.isDebugInstr())
          continue;
        if (mi.isUnconditionalBranch()) {
          explicitJump = true;
          continue;
        }
        if (!mi.isFullCopy() || mi.getNumOperands() != 2 ||
            mi.getOperand(1).isUndef()) {
          jump = false;
          continue;
        }
        Register dst = mi.getOperand(0).getReg(), src = mi.getOperand(1).getReg();
        if (dst == src)
          continue;
        if (!dst.isVirtual() || !src || !lis.hasInterval(dst)) {
          jump = false;
          continue;
        }
        const LiveInterval &result = lis.getInterval(dst);
        const VNInfo *defined = result.getVNInfoAt(lis.getInstructionIndex(mi).getRegSlot());
        if (!defined || defined != result.getVNInfoBefore(lis.getMBBEndIdx(&bb)) ||
            !lis.isLiveInToMBB(result, header) ||
            (src.isVirtual() && (!lis.hasInterval(src) ||
                                 lis.getInterval(src).overlaps(result)))) {
          jump = false;
          continue;
        }
        edge.copies.emplace_back(dst, src);
        registers.insert(dst);
        if (src.isVirtual())
          registers.insert(src);
      }
      if (edge.copies.empty())
        continue;
      edge.removableJump = jump && explicitJump;
      for (Register r : registers)
        incident[r].push_back(edges.size());
      edges.push_back(std::move(edge));
    }
  }

  bool contains(Register r) const { return incident.count(r); }

  template <class Locate> double savedJumps(Locate locate) const {
    double total = 0;
    for (const Edge &edge : edges) {
      if (edge.removableJump && llvm::all_of(edge.copies, [&](const auto &copy) {
            MCRegister home = locate(copy.first);
            return home && home == locate(copy.second);
          }))
        total += edge.frequency;
    }
    return total;
  }

  // Marginal saving relative to an unmatched copy. A shared jump earns its
  // bonus once, only for a placement that satisfies every copy on that edge.
  // locate() may use already planned homes for still-unassigned partners.
  template <class Locate, class AlreadyPriced>
  double gain(Register reg, MCRegister p, Locate locate, AlreadyPriced priced) const {
    auto found = incident.find(reg);
    if (found == incident.end())
      return 0;
    double total = 0;
    for (unsigned id : found->second) {
      const Edge &edge = edges[id];
      bool allMatch = edge.removableJump;
      unsigned savings = 0;
      for (auto [dst, src] : edge.copies) {
        if (dst == reg || src == reg) {
          Register partner = dst == reg ? src : dst;
          bool match = locate(partner) == p;
          if (match && !priced(partner))
            ++savings;
          allMatch &= match;
        } else if (allMatch) {
          MCRegister home = locate(dst);
          allMatch = home && home == locate(src);
        }
      }
      total += edge.frequency * (savings + unsigned(allMatch));
    }
    return total;
  }
};
} // namespace llvm::project_flow
#endif
