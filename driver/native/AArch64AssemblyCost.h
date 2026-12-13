#ifndef PROJECT_FLOW_AARCH64_ASSEMBLY_COST_H
#define PROJECT_FLOW_AARCH64_ASSEMBLY_COST_H

#include "llvm/ADT/StringRef.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace llvm::project_flow {

struct AArch64Instruction {
  std::string opcode;
  std::string operands;
};

struct AArch64Assembly {
  std::vector<std::uint32_t> words;
  std::map<std::uint64_t, AArch64Instruction> instructions;
};

struct AArch64AssemblyCost {
  double throughput;
  double cycles;
  double microOps;
  double stackDelay;
  double reloadDelay;
};

AArch64Assembly parseAArch64Assembly(StringRef text);
std::vector<std::vector<std::string>> enumerateAArch64Paths(const AArch64Assembly &assembly);
std::string aarch64MCAInput(const std::vector<std::vector<std::string>> &paths);
AArch64AssemblyCost readAArch64MCACost(const std::vector<std::vector<std::string>> &paths,
                                      StringRef report);
double aarch64SpillPosition(const AArch64Assembly &assembly);

} // namespace llvm::project_flow
#endif
