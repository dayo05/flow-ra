#ifndef PROJECT_FLOW_STATIC_COST_H
#define PROJECT_FLOW_STATIC_COST_H

#include "../AArch64AssemblyCost.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include <cstdint>
#include <filesystem>
#include <memory>

namespace llvm {
class MCAsmInfo;
class MCContext;
class MCDisassembler;
class MCInstrInfo;
class MCRegisterInfo;
class MCInstPrinter;
class MCSubtargetInfo;
class TargetMachine;
class TargetSchedModel;
} // namespace llvm

namespace llvm::project_flow {

/// Static per-instruction price for one function.
///
/// Every value comes from the target's own scheduling model queried in this
/// process: no objdump, no llvm-mca, no recompilation. Within a single graph
/// the price of an instruction is therefore a fixed number, and reducing work
/// can only lower the total, which is what the allocation planner needs.
struct StaticFunctionCost {
  double throughput = 0;
  double latency = 0;
  double microOps = 0;
  unsigned instructions = 0;
  unsigned unpriced = 0;
};

class AArch64StaticCostModel {
public:
  explicit AArch64StaticCostModel(StringRef cpu);
  ~AArch64StaticCostModel();
  AArch64StaticCostModel(const AArch64StaticCostModel &) = delete;
  AArch64StaticCostModel &operator=(const AArch64StaticCostModel &) = delete;

  bool valid() const { return disassembler != nullptr; }

  /// Decode a function body into words plus printable instructions. The text is
  /// used for the same spill-position and branch checks the disassembler output
  /// provided, without starting llvm-objdump.
  AArch64Assembly decode(ArrayRef<std::uint8_t> bytes, std::uint64_t address) const;

  /// Read one function's machine code straight out of an object file. This
  /// replaces \c llvm-objdump: same bytes, no child process, no text parse.
  /// Returns an empty assembly when the symbol or its section is missing.
  AArch64Assembly loadFunction(const std::filesystem::path &object,
                               StringRef name) const;

  /// Price an encoded instruction stream. Values are summed per instruction,
  /// so they are deterministic and monotone in the instruction mix.
  StaticFunctionCost price(ArrayRef<std::uint32_t> words) const;

  /// Price one decoded function in the same five terms llvm-mca reports, so a
  /// caller can swap the subprocess out without rescaling its ranking.
  /// Stack and reload delays come from an in-order issue model over the
  /// decoded stream: no scheduler, no timeline, just word order plus latency.
  /// A reload is charged only when the next instruction consumes the loaded
  /// register without waiting, matching the mca timeline term exactly.
  AArch64AssemblyCost priceAssembly(const AArch64Assembly &assembly) const;

  /// The spill-position term the llvm-mca path took from the disassembly:
  /// how late, on average, a word store lands before the first branch.
  /// Computed from the words alone so callers never need printed text.
  double spillPosition(ArrayRef<std::uint32_t> words,
                       const AArch64Assembly &assembly) const;

  /// Callee-saved registers stored in the prologue, plus one when the frame
  /// pointer is established. Opening a register is a first-use cost that the
  /// allocator report never counts as spill traffic: the value is not spilled,
  /// it only forces a save in the prologue and a restore at every exit. A plan
  /// that opens more of them pays a per-call cost the throughput sum misses.
  unsigned calleeSavedSaves(const AArch64Assembly &assembly) const;

private:
  std::unique_ptr<MCRegisterInfo> registers;
  std::unique_ptr<MCAsmInfo> assembly;
  std::unique_ptr<MCSubtargetInfo> subtarget;
  std::unique_ptr<MCInstrInfo> instructions;
  std::unique_ptr<MCContext> context;
  std::unique_ptr<MCDisassembler> disassembler;
  std::unique_ptr<MCInstPrinter> printer;
  std::unique_ptr<TargetMachine> machine;
  std::unique_ptr<TargetSchedModel> schedule;
};

} // namespace llvm::project_flow
#endif
