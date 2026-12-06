#include "AVRFlow.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <tuple>
#include <utility>
#include <vector>

namespace llvm::project_flow::avr {
namespace {
using Cost = std::int64_t;
using Entry = std::pair<Cost, int>;
constexpr Cost Infinity = std::numeric_limits<Cost>::max() / 4;

struct Gap {
  int start;
  int end;
  Cost reward;
  int forced;
};

struct Edge {
  int target;
  int reverse;
  int capacity;
  Cost cost;
};

using Graph = std::vector<std::vector<Edge>>;

int addEdge(Graph &graph, int from, int to, int capacity, Cost cost) {
  int index = static_cast<int>(graph[from].size());
  int reverse = static_cast<int>(graph[to].size());
  graph[from].push_back({to, reverse, capacity, cost});
  graph[to].push_back({from, index, 0, -cost});
  return index;
}

void sendRegisters(Graph &graph, int registers) {
  int size = static_cast<int>(graph.size());
  std::vector<Cost> potential(size, Infinity);
  potential[0] = 0;
  for (int node = 0; node < size; ++node) {
    for (const Edge &edge : graph[node]) {
      if (edge.capacity > 0)
        potential[edge.target] =
            std::min(potential[edge.target], potential[node] + edge.cost);
    }
  }

  std::vector<Cost> distance(size);
  std::vector<std::pair<int, int>> parent(size);
  while (registers > 0) {
    std::fill(distance.begin(), distance.end(), Infinity);
    distance[0] = 0;
    // The Python heap also breaks equal-distance ties by vertex number.
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
    queue.emplace(0, 0);
    while (!queue.empty()) {
      auto [length, node] = queue.top();
      queue.pop();
      if (length != distance[node])
        continue;
      for (int index = 0; index < static_cast<int>(graph[node].size()); ++index) {
        const Edge &edge = graph[node][index];
        if (edge.capacity == 0)
          continue;
        Cost reduced = edge.cost + potential[node] - potential[edge.target];
        Cost candidate = length + reduced;
        if (candidate < distance[edge.target]) {
          distance[edge.target] = candidate;
          parent[edge.target] = {node, index};
          queue.emplace(candidate, edge.target);
        }
      }
    }
    for (int node = 0; node < size; ++node)
      if (distance[node] != Infinity)
        potential[node] += distance[node];

    int amount = registers;
    for (int node = size - 1; node != 0; node = parent[node].first) {
      auto [prev, index] = parent[node];
      amount = std::min(amount, graph[prev][index].capacity);
    }
    for (int node = size - 1; node != 0; node = parent[node].first) {
      auto [prev, index] = parent[node];
      Edge &edge = graph[prev][index];
      edge.capacity -= amount;
      graph[edge.target][edge.reverse].capacity += amount;
    }
    registers -= amount;
  }
}
} // namespace

extern "C" int flow_avr_solve(int phases, const int *mandatory, int gapCount,
                              const Gap *gaps, int registers,
                              Cost mandatoryReward, unsigned char *keep) {
  try {
    Graph graph(phases + 1);
    std::vector<int> reservation(phases + 1);
    for (int i = 0; i < gapCount; ++i) {
      if (gaps[i].forced) {
        ++reservation[gaps[i].start];
        --reservation[gaps[i].end];
      }
    }

    int reserved = 0;
    for (int phase = 0; phase < phases; ++phase) {
      reserved += reservation[phase];
      int occupancy = mandatory[phase] + reserved;
      if (occupancy > registers)
        return 0;
      addEdge(graph, phase, phase + 1, registers, 0);
      if (occupancy > 0)
        addEdge(graph, phase, phase + 1, occupancy, -mandatoryReward);
    }

    std::vector<int> edgeIndex(gapCount, -1);
    bool hasOptionalGap = false;
    for (int i = 0; i < gapCount; ++i) {
      const auto &gap = gaps[i];
      keep[i] = gap.forced || gap.start == gap.end;
      if (!keep[i]) {
        edgeIndex[i] = addEdge(graph, gap.start, gap.end, 1, -gap.reward);
        hasOptionalGap = true;
      }
    }
    if (hasOptionalGap) {
      sendRegisters(graph, registers);
      for (int i = 0; i < gapCount; ++i)
        if (edgeIndex[i] >= 0)
          keep[i] = graph[gaps[i].start][edgeIndex[i]].capacity == 0;
    }
    return 1;
  } catch (...) {
    return -1;
  }
}

namespace {

struct TrafficGap {
  int start;
  int end;
  int value;
  Cost reload;
};

struct SearchNode {
  Cost bound;
  int order;
  std::vector<unsigned char> forced;
  std::vector<unsigned char> paid;
};

struct Later {
  bool operator()(const SearchNode &left, const SearchNode &right) const {
    return std::tie(left.bound, left.order) > std::tie(right.bound, right.order);
  }
};

} // namespace

// Values are indexed by name order so equal-cost branches agree with the
// original allocation. Every cuttable gap can trigger a value's first store.
extern "C" int flow_avr_traffic(int phases, const int *mandatory, int gapCount,
                                 const TrafficGap *input, int valueCount, int registers,
                                 int nodeLimit, unsigned char *bestKeep, TrafficResult *result) {
  try {
    constexpr int scale = 64;
    std::vector<std::vector<int>> byValue(valueCount);
    for (int i = 0; i < gapCount; ++i)
      if (input[i].start < input[i].end)
        byValue[input[i].value].push_back(i);
    std::vector<int> partial(valueCount);
    for (int value = 0; value < valueCount; ++value)
      if (!byValue[value].empty())
        partial[value] = scale / byValue[value].size();

    std::priority_queue<SearchNode, std::vector<SearchNode>, Later> pending;
    pending.push({0, 0, std::vector<unsigned char>(gapCount), std::vector<unsigned char>(valueCount)});
    result->total = Infinity;
    result->nodes = 0;
    int order = 1;
    std::vector<int> cuts(valueCount);
    std::vector<unsigned char> keep(gapCount);
    std::vector<Gap> gaps(gapCount);
    while (!pending.empty() && result->nodes < nodeLimit && pending.top().bound < result->total) {
      SearchNode state = pending.top();
      pending.pop();
      ++result->nodes;
      Cost mandatoryReward = 1;
      Cost scaledBound = scale * std::count(state.paid.begin(), state.paid.end(), 1);
      for (int i = 0; i < gapCount; ++i) {
        const auto &gap = input[i];
        const Cost reward = scale * gap.reload + (state.paid[gap.value] ? 0 : partial[gap.value]);
        gaps[i] = {gap.start, gap.end, reward, state.forced[i]};
        mandatoryReward += reward;
      }
      const int status = flow_avr_solve(phases, mandatory, gapCount, gaps.data(), registers,
                                        mandatoryReward, keep.data());
      if (status < 0)
        return status;
      if (status == 0)
        continue;
      std::fill(cuts.begin(), cuts.end(), 0);
      Cost actual = 0;
      int reloads = 0, stores = 0;
      for (int i = 0; i < gapCount; ++i) {
        if (keep[i])
          continue;
        ++reloads;
        stores += cuts[input[i].value]++ == 0;
        actual += input[i].reload;
        scaledBound += gaps[i].reward;
      }
      actual += stores;
      if (actual < result->total) {
        result->total = actual;
        result->stores = stores;
        result->reloads = reloads;
        std::copy(keep.begin(), keep.end(), bestKeep);
      }
      const Cost bound = (scaledBound + scale - 1) / scale;
      if (bound >= result->total)
        continue;
      int branch = -1;
      Cost smallest = Infinity;
      for (int value = 0; value < valueCount; ++value) {
        const Cost paidFraction = Cost(cuts[value]) * partial[value];
        if (cuts[value] && !state.paid[value] && byValue[value].size() > 1 && paidFraction < smallest) {
          smallest = paidFraction;
          branch = value;
        }
      }
      if (branch < 0)
        return -1;
      auto resident = state.forced;
      for (int i : byValue[branch])
        resident[i] = 1;
      pending.push({bound, order++, std::move(resident), state.paid});
      state.paid[branch] = 1;
      pending.push({bound, order++, std::move(state.forced), std::move(state.paid)});
    }
    result->lowerBound = pending.empty() ? result->total : std::min(result->total, pending.top().bound);
    return result->total == Infinity ? -1 : 1;
  } catch (...) {
    return -1;
  }
}

// Every instruction contributes consecutive read and write phases. Keep the
// SSA graph construction with the solver so clients only supply operands.
extern "C" int flow_avr_plan(int phases, const int *phaseOffsets, const TrafficAccess *accesses,
                              int valueCount, int registers, int nodeLimit,
                              RetainedAccess *retained, TrafficResult *result) {
  try {
    std::vector<int> mandatory(phases), previous(valueCount, -1);
    std::vector<TrafficGap> gaps;
    gaps.reserve(phaseOffsets[phases]);
    for (int phase = 0; phase < phases; ++phase) {
      mandatory[phase] = phaseOffsets[phase + 1] - phaseOffsets[phase];
      if (mandatory[phase] > registers)
        return -2;
      if (mandatory[phase] == 0)
        continue;
      std::vector<TrafficAccess> entries(accesses + phaseOffsets[phase], accesses + phaseOffsets[phase + 1]);
      std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.value < b.value; });
      for (const auto &operand : entries) {
        int &definition = previous[operand.value];
        if (phase % 2 == 0 && definition >= 0) {
          retained[gaps.size()] = {operand.value, definition / 2, phase / 2, 0};
          gaps.push_back({definition + 1, phase, operand.value, operand.reload});
        } else if (phase % 2 == 0 || definition >= 0) {
          return -2;
        }
        definition = phase;
      }
    }
    std::vector<unsigned char> keep(gaps.size());
    if (flow_avr_traffic(phases, mandatory.data(), gaps.size(), gaps.data(), valueCount,
                         registers, nodeLimit, keep.data(), result) < 0)
      return -1;
    for (unsigned i = 0; i < gaps.size(); ++i)
      retained[i].retained = keep[i];
    return gaps.size();
  } catch (...) {
    return -1;
  }
}

namespace {

std::uint32_t homeBit(int reg) { return std::uint32_t(1) << reg; }

int firstHome(std::uint32_t mask) {
  for (int reg = 0; reg < 32; ++reg)
    if (mask & homeBit(reg))
      return reg;
  return -1;
}

} // namespace

// Segment order is the access phase, then the virtual-register number.
// Preferences and exclusions refer to already colored input segments.
extern "C" int flow_avr_color(int count, const AVRSegment *segments, const int *preferences,
                               int *registers, unsigned char *exceptional) {
  try {
    using Active = std::pair<int, int>;
    std::priority_queue<Active, std::vector<Active>, std::greater<Active>> active;
    std::uint32_t occupied = 0;
    for (int index = 0; index < count; ++index) {
      const auto &segment = segments[index];
      while (!active.empty() && active.top().first < segment.firstPhase) {
        occupied &= ~homeBit(active.top().second);
        active.pop();
      }
      auto available = segment.legalHomes & ~occupied;
      if (!available)
        return 0;

      int home = -1;
      std::uint32_t preferred = 0;
      for (int i = 0; i < segment.preferenceCount; ++i) {
        const int input = preferences[segment.preferenceOffset + i];
        if (input >= index)
          continue;
        const int reg = registers[input];
        if (!(available & homeBit(reg)))
          continue;
        if (segment.preserveOrder) {
          home = reg;
          break;
        }
        preferred |= homeBit(reg);
      }
      if (preferred)
        home = firstHome(preferred);
      exceptional[index] = 0;
      if (home < 0 && segment.avoid >= 0) {
        const auto avoid = homeBit(registers[segment.avoid]);
        if (available == avoid)
          exceptional[index] = 1;
        else
          available &= ~avoid;
      }
      if (home < 0)
        home = firstHome(available);
      registers[index] = home;
      occupied |= homeBit(home);
      active.emplace(segment.lastPhase, home);
    }
    return 1;
  } catch (...) {
    return -1;
  }
}

} // namespace llvm::project_flow::avr
