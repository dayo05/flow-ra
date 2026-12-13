#ifndef PROJECT_FLOW_AARCH64_PLACEMENT_H
#define PROJECT_FLOW_AARCH64_PLACEMENT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include <filesystem>
#include <string>

namespace llvm::project_flow {

void allocateAArch64(ArrayRef<std::string> backend, StringRef plugin, StringRef cpu,
                     const std::filesystem::path &ir, const std::filesystem::path &output,
                     const std::filesystem::path &report = {});

} // namespace llvm::project_flow
#endif
