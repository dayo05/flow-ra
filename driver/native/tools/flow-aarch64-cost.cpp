#include "../AArch64AssemblyCost.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include <iomanip>
#include <iostream>
#include <stdexcept>

using namespace llvm;
using namespace llvm::project_flow;

static std::unique_ptr<MemoryBuffer> read(StringRef file) {
  auto buffer = MemoryBuffer::getFileOrSTDIN(file);
  if (!buffer)
    throw std::runtime_error(buffer.getError().message());
  return std::move(*buffer);
}

int main(int argc, char **argv) {
  if (argc < 2 || argc > 3) {
    errs() << "usage: flow-aarch64-cost disassembly [mca.json]\n";
    return 2;
  }
  try {
    const auto assembly = parseAArch64Assembly(read(argv[1])->getBuffer());
    const auto paths = enumerateAArch64Paths(assembly);
    if (argc == 2) {
      outs() << aarch64MCAInput(paths);
      return 0;
    }
    const auto cost = readAArch64MCACost(paths, read(argv[2])->getBuffer());
    std::cout << std::setprecision(17) << cost.throughput << ' ' << cost.cycles << ' '
              << cost.microOps << ' ' << cost.stackDelay << ' ' << cost.reloadDelay << ' '
              << aarch64SpillPosition(assembly) << '\n';
  } catch (const std::exception &error) {
    errs() << error.what() << '\n';
    return 1;
  }
}
