#ifndef PROJECT_FLOW_AVR_FLOW_H
#define PROJECT_FLOW_AVR_FLOW_H

#include <cstdint>

namespace llvm::project_flow::avr {

struct TrafficResult {
  std::int64_t total;
  std::int64_t lowerBound;
  int nodes;
  int stores;
  int reloads;
};

struct TrafficAccess {
  int value;
  std::int64_t reload;
};

struct RetainedAccess {
  int value;
  int previousInstruction;
  int instruction;
  unsigned char retained;
};

struct AVRSegment {
  int firstPhase;
  int lastPhase;
  std::uint32_t legalHomes;
  int preferenceOffset;
  int preferenceCount;
  int avoid;
  int preserveOrder;
};

extern "C" int flow_avr_plan(int phases, const int *phaseOffsets,
                             const TrafficAccess *accesses, int valueCount,
                             int registers, int nodeLimit,
                             RetainedAccess *retained, TrafficResult *result);

extern "C" int flow_avr_color(int count, const AVRSegment *segments,
                              const int *preferences, int *registers,
                              unsigned char *exceptional);

} // namespace llvm::project_flow::avr

#endif
