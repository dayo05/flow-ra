#include "ToolProcess.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include <stdexcept>

extern char **environ;

namespace llvm::project_flow {
namespace fs = std::filesystem;

ScratchDirectory::ScratchDirectory(const fs::path &parent, StringRef prefix) {
  SmallString<128> name;
  const std::string model = (parent / prefix.str()).string();
  if (const auto error = sys::fs::createUniqueDirectory(model, name))
    throw std::runtime_error(error.message());
  directory = name.str().str();
}

ScratchDirectory::~ScratchDirectory() {
  std::error_code ignored;
  fs::remove_all(directory, ignored);
}

std::string readFile(const fs::path &file) {
  auto buffer = MemoryBuffer::getFile(file.string());
  if (!buffer)
    throw std::runtime_error(file.string() + ": " + buffer.getError().message());
  return (*buffer)->getBuffer().str();
}

void writeFile(const fs::path &file, StringRef bytes) {
  std::error_code error;
  raw_fd_ostream stream(file.string(), error);
  if (error)
    throw std::runtime_error(file.string() + ": " + error.message());
  stream << bytes;
  stream.flush();
  if (stream.has_error())
    throw std::runtime_error("cannot write " + file.string());
}

std::string runTool(ArrayRef<std::string> command, const fs::path &scratch, StringRef plugin,
                    bool capture, std::optional<StringRef> input) {
  if (command.empty())
    throw std::invalid_argument("missing command");
  const auto program = sys::findProgramByName(command.front());
  if (!program)
    throw std::runtime_error(command.front() + ": " + program.getError().message());
  SmallVector<StringRef, 32> args(command.begin(), command.end());
  SmallVector<StringRef, 64> variables;
  std::string loader;
  if (!plugin.empty()) {
#ifdef __APPLE__
    const StringRef key = "DYLD_INSERT_LIBRARIES=";
#else
    const StringRef key = "LD_PRELOAD=";
#endif
    loader = key.str() + plugin.str();
    for (auto **entry = environ; *entry; ++entry) {
      StringRef variable(*entry);
      if (variable.consume_front(key)) {
        if (!variable.empty())
          loader += ':' + variable.str();
      } else {
        variables.emplace_back(*entry);
      }
    }
    variables.emplace_back(loader);
  }
  std::optional<ArrayRef<StringRef>> environment;
  if (!plugin.empty())
    environment = variables;
  const auto in = (scratch / "tool.stdin").string();
  const auto out = (scratch / "tool.stdout").string();
  const auto stderrFile = (scratch / "tool.stderr").string();
  if (input)
    writeFile(in, *input);
  std::optional<StringRef> redirects[] = {std::nullopt, std::nullopt, std::nullopt};
  if (input)
    redirects[0] = in;
  if (capture) {
    // LLVM's POSIX spawn redirection may open without O_TRUNC.
    writeFile(out, "");
    writeFile(stderrFile, "");
    redirects[1] = out;
    redirects[2] = stderrFile;
  }
  std::string error;
  const int status = sys::ExecuteAndWait(*program, args, environment, redirects, 0, 0, &error);
  if (status != 0) {
    if (capture && fs::is_regular_file(stderrFile))
      error += readFile(stderrFile);
    throw std::runtime_error(command.front() + " failed (" + std::to_string(status) + "): " + error);
  }
  return capture ? readFile(out) : std::string();
}

} // namespace llvm::project_flow
