#ifndef PROJECT_FLOW_THUMB_ALLOCATION_COST_H
#define PROJECT_FLOW_THUMB_ALLOCATION_COST_H

#include <tuple>

namespace llvm::project_flow {

struct ThumbAllocationCost {
  double weighted;
  double instructions;
  double stores;
  double reloads;
  double versions;
  double bytes;

  double spills() const { return stores + reloads; }
  double staticWork() const { return instructions + stores + 2 * reloads; }
  auto lifetimeRank() const { return std::tuple(weighted, bytes, staticWork()); }
  double physicalRank() const { return weighted + bytes / 2; }

  bool allowsLifetimeComparedTo(const ThumbAllocationCost &base) const {
    return staticWork() <= base.staticWork() && bytes <= base.bytes &&
           (weighted < base.weighted || versions > 0);
  }
  bool allowsPhysicalComparedTo(const ThumbAllocationCost &base) const {
    return instructions <= base.instructions && spills() <= base.spills() &&
           weighted < base.weighted;
  }
};

} // namespace llvm::project_flow
#endif
