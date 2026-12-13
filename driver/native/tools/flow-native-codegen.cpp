#include "AArch64Placement.h"
#include "ThumbPlacement.h"
#include "ToolProcess.h"
#include "llvm/Support/raw_ostream.h"
#include <filesystem>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::project_flow;
namespace fs = std::filesystem;

int main(int argc, char **argv) {
  if (argc < 6) {
    errs() << "usage: flow-native-codegen LLVM_PREFIX PLUGIN CPU INPUT.ll OUTPUT.o [llc options]\n";
    return 2;
  }
  try {
    const fs::path tools = fs::absolute(argv[1]) / "bin";
    const fs::path input = fs::canonical(argv[4]);
    const fs::path output = fs::absolute(argv[5]);
    const std::string cpu(argv[3]);
    ScratchDirectory temp(output.parent_path(), "flow-codegen");
    const fs::path object = temp.path() / "module.o";
    std::vector<std::string> flags{(tools / "llc").string(), "-O3", "-verify-machineinstrs",
        "-function-sections", "-data-sections", "-mcpu=" + cpu, "-regalloc=project-flow"};
    const bool thumb = cpu == "cortex-m33";
    if (thumb)
      flags.push_back("-verify-regalloc");
    else
      flags.insert(flags.end(), {"-flow-ra-commit-gaps", "-flow-ra-arm64-costs"});
    fs::path report;
    ThumbDiagnostics diagnostics;
    for (int i = 6; i < argc; ++i) {
      StringRef option(argv[i]);
      if (option.consume_front("--report-output="))
        report = fs::absolute(option.str());
      else if (thumb && option.consume_front("--schedule-output="))
        diagnostics.scheduled = fs::absolute(option.str());
      else if (thumb && option.consume_front("--spill-output="))
        diagnostics.spills = fs::absolute(option.str());
      else
        flags.emplace_back(option.str());
    }
    if (thumb) {
      diagnostics.report = report;
      allocateThumb(flags, argv[2], input, object, diagnostics);
    } else
      allocateAArch64(flags, argv[2], cpu, input, object, report);
    fs::rename(object, output);
  } catch (const std::exception &error) {
    errs() << error.what() << '\n';
    return 1;
  }
  return 0;
}
