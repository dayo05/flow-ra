#ifndef PROJECT_FLOW_TOOL_PROCESS_H
#define PROJECT_FLOW_TOOL_PROCESS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include <filesystem>
#include <optional>
#include <string>

namespace llvm::project_flow {

class ScratchDirectory {
  std::filesystem::path directory;

public:
  explicit ScratchDirectory(const std::filesystem::path &parent, StringRef prefix);
  ScratchDirectory(const ScratchDirectory &) = delete;
  ScratchDirectory &operator=(const ScratchDirectory &) = delete;
  ~ScratchDirectory();
  const std::filesystem::path &path() const { return directory; }
};

std::string readFile(const std::filesystem::path &file);
void writeFile(const std::filesystem::path &file, StringRef bytes);
std::string runTool(ArrayRef<std::string> command, const std::filesystem::path &scratch,
                    StringRef plugin = {}, bool capture = false,
                    std::optional<StringRef> input = std::nullopt);

} // namespace llvm::project_flow
#endif
