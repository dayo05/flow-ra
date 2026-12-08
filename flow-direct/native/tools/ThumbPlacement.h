#ifndef PROJECT_FLOW_THUMB_PLACEMENT_H
#define PROJECT_FLOW_THUMB_PLACEMENT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include <filesystem>
#include <string>

namespace llvm::project_flow {

struct ThumbDiagnostics {
  std::filesystem::path report;
  std::filesystem::path scheduled;
  std::filesystem::path spills;
};

void allocateThumb(ArrayRef<std::string> backend, StringRef plugin,
                   const std::filesystem::path &ir, const std::filesystem::path &output,
                   const ThumbDiagnostics &diagnostics = {});

} // namespace llvm::project_flow
#endif
