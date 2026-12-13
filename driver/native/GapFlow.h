// Minimum-cost register residency between consecutive accesses in one block.
#ifndef PROJECT_FLOW_GAP_FLOW_H
#define PROJECT_FLOW_GAP_FLOW_H

#include <algorithm>
#include <cstdint>
#include <limits>
#include <queue>
#include <tuple>
#include <vector>

namespace llvm::project_flow {

struct GapArc {
  unsigned begin, end;  // Half-open optional phases, excluding mandatory uses.
  std::int64_t benefit; // Cost saved if the value remains resident.
};

struct GapPlan {
  bool feasible;
  std::vector<bool> keep;
  std::int64_t savedCost;
};

namespace gap_detail {
// Lexicographic costs enforce every mandatory arc before optimizing keep
// benefits. They avoid a guessed large penalty for required register uses.
struct Cost {
  std::int64_t required, value;

  bool operator<(Cost rhs) const {
    return std::tie(required, value) < std::tie(rhs.required, rhs.value);
  }
  Cost operator+(Cost rhs) const {
    return {required + rhs.required, value + rhs.value};
  }
  Cost operator-(Cost rhs) const {
    return {required - rhs.required, value - rhs.value};
  }
};

struct Edge {
  unsigned to, reverse, capacity;
  Cost cost;
};
using Network = std::vector<std::vector<Edge>>;

inline unsigned addEdge(Network &graph, unsigned from, unsigned to,
                        unsigned capacity, Cost cost) {
  unsigned forward = graph[from].size();
  unsigned backward = graph[to].size();
  graph[from].push_back({to, backward, capacity, cost});
  graph[to].push_back({from, forward, 0, Cost{0, 0} - cost});
  return forward;
}

struct Visit {
  Cost distance;
  unsigned node;
  bool operator<(const Visit &rhs) const {
    if (rhs.distance < distance)
      return true;
    if (distance < rhs.distance)
      return false;
    return node > rhs.node;
  }
};
} // namespace gap_detail

// K units cross the timeline. A unit can consume adjacent phase arcs or use
// a capacity-one shortcut, reserving a register for that gap. The caller
// supplies the distinct occupied lanes at each phase (fixed/alias interference
// and mandatory access demand). Where physical homes are not interchangeable,
// it must also check individual register legality when realizing the plan.
inline GapPlan solveGaps(unsigned registers,
                         const std::vector<unsigned> &occupied,
                         const std::vector<GapArc> &gaps) {
  using namespace gap_detail;
  GapPlan result{false, std::vector<bool>(gaps.size()), 0};
  if (occupied.size() >= std::numeric_limits<unsigned>::max() ||
      std::any_of(occupied.begin(), occupied.end(),
                  [registers](unsigned used) { return used > registers; }))
    return result;
  std::int64_t sum = 0;
  for (const GapArc &g : gaps) {
    // Leave headroom for reduced costs and path distances.
    if (g.begin > g.end || g.end > occupied.size() || g.benefit < 0 ||
        g.benefit > std::numeric_limits<std::int64_t>::max() / 8 - sum)
      return result;
    sum += g.benefit;
  }
  unsigned end = occupied.size();
  Network graph(end + 1);
  for (unsigned p = 0; p < end; ++p) {
    if (occupied[p])
      addEdge(graph, p, p + 1, occupied[p], {-1, 0});
    if (registers > occupied[p])
      addEdge(graph, p, p + 1, registers - occupied[p], {0, 0});
  }
  std::vector<unsigned> edgeOf(gaps.size());
  for (std::size_t i = 0; i < gaps.size(); ++i) {
    const GapArc &g = gaps[i];
    if (g.begin < g.end && g.benefit)
      edgeOf[i] = addEdge(graph, g.begin, g.end, 1, {0, -g.benefit});
  }
  if (registers && end) {
    const Cost infinity{std::numeric_limits<std::int64_t>::max(), 0};
    // Initial positive-capacity edges go forward. The exact DAG distances
    // are feasible potentials for Dijkstra on every subsequent residual graph.
    std::vector<Cost> potential(end + 1, infinity);
    potential[0] = {0, 0};
    for (unsigned p = 0; p < end; ++p)
      for (const Edge &e : graph[p])
        if (e.capacity)
          potential[e.to] = std::min(potential[e.to], potential[p] + e.cost);

    unsigned remaining = registers;
    while (remaining) {
      std::vector<Cost> distance(end + 1, infinity);
      std::vector<unsigned> previous(end + 1), byEdge(end + 1);
      std::priority_queue<Visit> queue;
      distance[0] = {0, 0};
      queue.push({distance[0], 0});
      while (!queue.empty()) {
        Visit top = queue.top();
        queue.pop();
        unsigned p = top.node;
        if (distance[p] < top.distance)
          continue;
        for (unsigned i = 0; i < graph[p].size(); ++i) {
          const Edge &e = graph[p][i];
          if (!e.capacity)
            continue;
          Cost next = distance[p] + e.cost + potential[p] - potential[e.to];
          if (next < distance[e.to]) {
            distance[e.to] = next;
            previous[e.to] = p;
            byEdge[e.to] = i;
            queue.push({next, e.to});
          }
        }
      }
      if (!(distance[end] < infinity))
        return result;
      for (unsigned p = 0; p <= end; ++p)
        if (distance[p] < infinity)
          potential[p] = potential[p] + distance[p];
      unsigned units = remaining;
      for (unsigned p = end; p; p = previous[p])
        units = std::min(units, graph[previous[p]][byEdge[p]].capacity);
      for (unsigned p = end; p; p = previous[p]) {
        Edge &e = graph[previous[p]][byEdge[p]];
        e.capacity -= units;
        graph[p][e.reverse].capacity += units;
      }
      remaining -= units;
    }
  }
  for (std::size_t i = 0; i < gaps.size(); ++i) {
    const GapArc &g = gaps[i];
    if (g.benefit &&
        (g.begin == g.end || !graph[g.begin][edgeOf[i]].capacity)) {
      result.keep[i] = true;
      result.savedCost += g.benefit;
    }
  }
  result.feasible = true;
  return result;
}

// Some targets split their registers into tiers that are not interchangeable.
// Thumb-2 on Cortex-M33 is the motivating case: r0-r7 reach the 16-bit
// encodings, r8-r12 only the 32-bit ones, and the target narrows an
// instruction only when every explicit operand is low. One capacity number
// therefore over-counts: a value parked in r9 is "resident" but buys none of
// the narrow forms the plan was optimising for.
//
// Running the same flow twice, cheapest tier first, resolves this without a
// new solver. The first pass only sees values whose uses all fit the narrow
// tier and can therefore actually reach the cheap encodings; whatever it
// keeps holds a narrow lane. The second pass releases the restriction: it
// sees the remaining values against every register, with the first pass'
// keeps already charged as occupancy.
//
// This is a two-stage decomposition of the exact problem, not an
// approximation of it: stage one commits the narrow-tier decisions the
// encoding cost depends on, and stage two has full freedom for the rest.
inline GapPlan solveTieredGaps(unsigned narrowRegisters, unsigned allRegisters,
                               const std::vector<unsigned> &narrowOccupied,
                               const std::vector<unsigned> &occupied,
                               const std::vector<GapArc> &gaps,
                               const std::vector<bool> &narrowEligible) {
  GapPlan result{false, std::vector<bool>(gaps.size()), 0};
  if (narrowOccupied.size() != occupied.size() || gaps.size() != narrowEligible.size())
    return result;

  // Stage one: only the values that can encode narrow compete for the narrow
  // tier, so the flow sees the true narrow pressure rather than the average.
  std::vector<GapArc> narrowGaps;
  std::vector<unsigned> narrowIndex;
  for (std::size_t i = 0; i < gaps.size(); ++i)
    if (narrowEligible[i]) {
      narrowGaps.push_back(gaps[i]);
      narrowIndex.push_back(unsigned(i));
    }
  if (!narrowGaps.empty()) {
    const GapPlan narrow = solveGaps(narrowRegisters, narrowOccupied, narrowGaps);
    if (!narrow.feasible)
      return result;
    for (std::size_t i = 0; i < narrowGaps.size(); ++i)
      if (narrow.keep[i]) {
        result.keep[narrowIndex[i]] = true;
        result.savedCost += narrowGaps[i].benefit;
      }
  }

  // Stage two: the remaining values see every register. Lanes taken by stage
  // one are already spent, so they are charged before the second solve.
  std::vector<unsigned> remaining = occupied;
  std::vector<GapArc> rest;
  std::vector<unsigned> restIndex;
  std::vector<std::int64_t> delta(occupied.size() + 1);
  for (std::size_t i = 0; i < gaps.size(); ++i) {
    if (result.keep[i]) {
      ++delta[gaps[i].begin];
      --delta[gaps[i].end];
      continue;
    }
    rest.push_back(gaps[i]);
    restIndex.push_back(unsigned(i));
  }
  std::int64_t count = 0;
  for (std::size_t p = 0; p < remaining.size(); ++p) {
    count += delta[p];
    remaining[p] += unsigned(count);
  }
  if (!rest.empty()) {
    const GapPlan wide = solveGaps(allRegisters, remaining, rest);
    if (!wide.feasible)
      return result;
    for (std::size_t i = 0; i < rest.size(); ++i)
      if (wide.keep[i]) {
        result.keep[restIndex[i]] = true;
        result.savedCost += rest[i].benefit;
      }
  }
  result.feasible = true;
  return result;
}

} // namespace llvm::project_flow
#endif
