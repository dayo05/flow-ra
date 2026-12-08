#include "StaticCost.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCDisassembler/MCDisassembler.h"
#include "llvm/MC/MCInstPrinter.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSchedule.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Object/SymbolSize.h"
#include <utility>
#include "llvm/Support/TargetSelect.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include <algorithm>
#include <map>
#include <regex>
#include <set>
#include <vector>

using namespace llvm;

namespace llvm::project_flow {
namespace {

// LLVM 24 changed the MC entry points this file drives from `const Triple &`
// arguments to `StringRef`, and MCContext from references to pointers. The
// change landed after the SDK these sources were first built against. Where a
// spelling exists in both revisions it is used directly; where it does not, the
// member's own type decides, so one source file builds against either.
namespace mc_compat {

// Target lookup keeps a (StringRef ArchName, Triple &, std::string &) overload
// in both revisions. An empty architecture name means "look up by triple", so
// the call is identical everywhere and no detection is needed.
inline const Target *lookupTarget(Triple &triple, std::string &error) {
  return TargetRegistry::lookupTarget("", triple, error);
}

// LLVM 24 changed the MC entry points driven here: the triple parameter went
// from `const Triple &` to `StringRef`, and MCContext took the asm-info and
// register-info by reference before the change and by pointer after it. Each
// adapter below converts to either spelling, so the same call compiles against
// both. Overload resolution still sees exactly one candidate, because each
// revision declares the member only once, and constructing MCContext with a
// pointer or a reference is likewise unambiguous per revision. No `if
// constexpr` and no preprocessor version test is involved; a third spelling
// would fail loudly at the call site rather than silently pick a stale branch.
struct TripleAdapter {
  const Triple &value;
  operator const Triple &() const { return value; }
  operator StringRef() const { return value.str(); }
};

struct AsmInfoAdapter {
  MCAsmInfo &value;
  operator const MCAsmInfo &() const { return value; }
  operator const MCAsmInfo *() const { return &value; }
};

struct RegInfoAdapter {
  MCRegisterInfo &value;
  operator const MCRegisterInfo &() const { return value; }
  operator const MCRegisterInfo *() const { return &value; }
};

struct SubtargetAdapter {
  MCSubtargetInfo &value;
  operator const MCSubtargetInfo &() const { return value; }
  operator const MCSubtargetInfo *() const { return &value; }
};

inline MCRegisterInfo *createRegInfo(const Target &target, const Triple &triple) {
  return target.createMCRegInfo(TripleAdapter{triple});
}

inline MCAsmInfo *createAsmInfo(const Target &target, const MCRegisterInfo &registers,
                                const Triple &triple, const MCTargetOptions &options) {
  return target.createMCAsmInfo(registers, TripleAdapter{triple}, options);
}

inline MCSubtargetInfo *createSubtargetInfo(const Target &target, const Triple &triple,
                                            StringRef cpu, StringRef features) {
  return target.createMCSubtargetInfo(TripleAdapter{triple}, cpu, features);
}

inline std::unique_ptr<TargetMachine> createMachine(const Target &target, const Triple &triple,
                                                    StringRef cpu) {
  return std::unique_ptr<TargetMachine>(target.createTargetMachine(
      TripleAdapter{triple}, cpu, "", TargetOptions{}, std::nullopt, std::nullopt));
}

inline std::unique_ptr<MCContext> createContext(const Triple &triple, MCAsmInfo &asmInfo,
                                                MCRegisterInfo &registers,
                                                MCSubtargetInfo &subtarget) {
  return std::make_unique<MCContext>(triple, AsmInfoAdapter{asmInfo},
                                     RegInfoAdapter{registers}, SubtargetAdapter{subtarget});
}

} // namespace mc_compat

// The target registry is process-global; initialise it once.
void initialiseTargets() {
  static const bool once = [] {
    InitializeAllTargetInfos();
    InitializeAllTargetMCs();
    InitializeAllDisassemblers();
    InitializeAllTargets();
    return true;
  }();
  (void)once;
}

} // namespace

AArch64StaticCostModel::AArch64StaticCostModel(StringRef cpuName) {
  initialiseTargets();
  Triple triple("arm64-apple-macos11");
  std::string error;
  const Target *target = mc_compat::lookupTarget(triple, error);
  if (!target)
    return;
  registers.reset(mc_compat::createRegInfo(*target, triple));
  assembly.reset(mc_compat::createAsmInfo(*target, *registers, triple, MCTargetOptions()));
  subtarget.reset(mc_compat::createSubtargetInfo(*target, triple, cpuName, ""));
  instructions.reset(target->createMCInstrInfo());
  if (!registers || !assembly || !subtarget || !instructions)
    return;
  context = mc_compat::createContext(triple, *assembly, *registers, *subtarget);
  disassembler.reset(target->createMCDisassembler(*subtarget, *context));
  if (!disassembler)
    return;
  // The printer reuses the disassembler's MCContext, so decoded instructions
  // render exactly like llvm-objdump's output for the same bytes.
  printer.reset(target->createMCInstPrinter(triple, assembly->getAssemblerDialect(),
                                            *assembly, *instructions, *registers));
  if (!printer)
    return;

  // The CodeGen subtarget is owned by the machine and only depends on the
  // triple and CPU, so a single module-scope function supplies it.
  static LLVMContext llvmContext;
  static Module module("static-cost", llvmContext);
  static Function *function = Function::Create(
      FunctionType::get(Type::getVoidTy(llvmContext), false), GlobalValue::ExternalLinkage,
      "cost", &module);
  machine = mc_compat::createMachine(*target, triple, cpuName);
  if (!machine)
    return;
  const TargetSubtargetInfo *codeGenSubtarget = machine->getSubtargetImpl(*function);
  if (!codeGenSubtarget)
    return;
  schedule = std::make_unique<TargetSchedModel>();
  schedule->init(codeGenSubtarget);
}

AArch64StaticCostModel::~AArch64StaticCostModel() = default;

StaticFunctionCost AArch64StaticCostModel::price(ArrayRef<std::uint32_t> words) const {
  StaticFunctionCost cost;
  if (!disassembler || !schedule)
    return cost;
  const MCSchedModel &model = *schedule->getMCSchedModel();
  cost.instructions = words.size();
  for (std::uint32_t word : words) {
    const std::uint8_t bytes[4] = {std::uint8_t(word), std::uint8_t(word >> 8),
                                   std::uint8_t(word >> 16), std::uint8_t(word >> 24)};
    MCInst instruction;
    std::uint64_t size = 0;
    if (disassembler->getInstruction(instruction, size, ArrayRef<std::uint8_t>(bytes, 4), 0,
                                     nulls()) != MCDisassembler::Success ||
        size != 4) {
      // Keep the stream length equal to the encoding length so a decoder
      // failure cannot make a candidate look cheaper.
      cost.throughput += 1.0;
      cost.latency += 1.0;
      cost.microOps += 1.0;
      ++cost.unpriced;
      continue;
    }
    // Reciprocal throughput and latency are the same numbers llvm-mca reports
    // per instruction; both come from this hardware model.
    const double throughput = schedule->computeReciprocalThroughput(instruction);
    cost.throughput += throughput > 0 ? throughput : 1.0;
    cost.latency += schedule->computeInstrLatency(instruction);
    // Micro-ops are only read for a tie-break. Prefer the target's resolved
    // scheduling class and fall back to the issue-width equivalent.
    unsigned microOps = 0;
    const unsigned rawClass = instructions->get(instruction.getOpcode()).getSchedClass();
    unsigned resolved = subtarget->resolveVariantSchedClass(
        rawClass, &instruction, instructions.get(), model.getProcessorID());
    const MCSchedClassDesc *descriptor =
        model.getSchedClassDesc(resolved ? resolved : rawClass);
    if (descriptor && descriptor->isValid() && !descriptor->isVariant())
      microOps = descriptor->NumMicroOps;
    if (!microOps)
      microOps = unsigned(throughput * model.IssueWidth + 0.5);
    cost.microOps += microOps ? microOps : 1;
  }
  return cost;
}

namespace {

// Same shapes the llvm-objdump parser recognises, applied to printed text.
bool isConditional(StringRef op) {
  return op == "cbz" || op == "cbnz" || op == "tbz" || op == "tbnz" || op.starts_with("b.");
}

bool readsFirstOperand(StringRef op) {
  return op == "cbz" || op == "cbnz" || op == "tbz" || op == "tbnz" || op == "cmp" ||
         op == "cmn" || op == "tst" || op == "str" || op == "stp" || op == "stur" ||
         op == "movk";
}

std::set<std::string> gprNames(StringRef operands) {
  static const std::regex gpr(R"(\b[wx](\d+)\b)");
  std::set<std::string> values;
  const std::string text = operands.str();
  for (std::sregex_iterator it(text.begin(), text.end(), gpr), end; it != end; ++it)
    values.insert((*it)[1].str());
  return values;
}

} // namespace

AArch64Assembly
AArch64StaticCostModel::loadFunction(const std::filesystem::path &object,
                                     StringRef name) const {
  AArch64Assembly assembly;
  if (!disassembler || !printer)
    return assembly;
  auto file = object::ObjectFile::createObjectFile(StringRef(object.string()));
  if (!file) {
    consumeError(file.takeError());
    return assembly;
  }
  const object::ObjectFile &binary = *file->getBinary();
  // SymbolRef has no size accessor, so ask the same helper llvm-objdump uses:
  // it diffs consecutive addresses inside a section to recover each extent.
  const std::vector<std::pair<object::SymbolRef, std::uint64_t>> sizes =
      object::computeSymbolSizes(binary);
  const std::string mangled = ("_" + name).str();

  for (const auto &[symbol, size] : sizes) {
    auto symbolName = symbol.getName();
    if (!symbolName) {
      consumeError(symbolName.takeError());
      continue;
    }
    if (*symbolName != mangled && *symbolName != name)
      continue;
    if (!size)
      continue;
    auto address = symbol.getAddress();
    if (!address) {
      consumeError(address.takeError());
      continue;
    }
    auto section = symbol.getSection();
    if (!section || *section == binary.section_end()) {
      consumeError(section.takeError());
      continue;
    }
    auto contents = (*section)->getContents();
    if (!contents) {
      consumeError(contents.takeError());
      continue;
    }
    const std::uint64_t begin = *address;
    const std::uint64_t sectionAddress = (*section)->getAddress();
    if (begin < sectionAddress)
      continue;
    const std::uint64_t offset = begin - sectionAddress;
    if (offset + size > contents->size())
      continue;
    return decode(ArrayRef<std::uint8_t>(
                      reinterpret_cast<const std::uint8_t *>(contents->data() + offset), size),
                  begin);
  }
  return assembly;
}

AArch64AssemblyCost
AArch64StaticCostModel::priceAssembly(const AArch64Assembly &assembly) const {
  AArch64AssemblyCost cost{};
  if (!disassembler || !schedule || assembly.instructions.empty())
    return cost;

  // Cheap classifiers run on every instruction. The regex form cost ~0.6us
  // per word, which dwarfed the scheduling lookup it guards.
  const auto isStackUpdate = [](StringRef operands) {
    return operands.starts_with("sp,") || operands.contains("[sp");
  };
  // Recognise "ldr/str/ldp/stp/ldur/stur wN|xN, [sp]" and pull the offset out
  // by hand; only a handful of instructions take this path per function.
  const auto stackAccess = [](StringRef opcode, StringRef operands, long &offset,
                              int &width) {
    const bool isStore = opcode == "str" || opcode == "stp" || opcode == "stur";
    const bool isLoad = opcode == "ldr" || opcode == "ldp" || opcode == "ldur";
    if (!isStore && !isLoad)
      return false;
    const std::size_t bracket = operands.find("[sp");
    if (bracket == StringRef::npos)
      return false;
    const StringRef base = operands.slice(0, bracket);
    const char regWidth = base.contains(" x") ? 'x' : 'w';
    const bool pair = opcode.size() == 3 && opcode[2] == 'p';
    width = (regWidth == 'w' ? 4 : 8) * (pair ? 2 : 1);
    offset = 0;
    const std::size_t comma = operands.find('#', bracket);
    if (comma != StringRef::npos) {
      const StringRef number = operands.substr(comma + 1).take_while(
          [](char c) { return c == '-' || c == 'x' || isHexDigit(c) || isDigit(c); });
      long parsed = 0;
      if (!number.getAsInteger(0, parsed))
        offset = parsed;
    }
    return true;
  };

  const MCSchedModel &model = *schedule->getMCSchedModel();
  const unsigned dispatchWidth = model.IssueWidth ? model.IssueWidth : 1;
  const unsigned processor = model.getProcessorID();
  std::vector<double> resourceUse(model.getNumProcResourceKinds(), 0.0);
  unsigned totalMicroOps = 0;
  double issue = 0, chainEnd = 0, stackDelay = 0, reloadDelay = 0;
  std::map<long, double> lastStore;

  const std::uint64_t baseAddress = assembly.instructions.begin()->first;
  for (std::size_t index = 0; index < assembly.words.size(); ++index) {
    const std::uint32_t word = assembly.words[index];
    const std::uint64_t address = baseAddress + index * 4;
    const auto printed = assembly.instructions.find(address);
    if (printed == assembly.instructions.end())
      break;
    const std::uint8_t bytes[4] = {std::uint8_t(word), std::uint8_t(word >> 8),
                                   std::uint8_t(word >> 16), std::uint8_t(word >> 24)};
    MCInst instruction;
    std::uint64_t size = 0;
    if (disassembler->getInstruction(instruction, size, ArrayRef<std::uint8_t>(bytes, 4),
                                     address, nulls()) != MCDisassembler::Success ||
        size != 4)
      continue;

    // Resolve the variant class the way the scheduler does, then read the
    // descriptor directly: TargetSchedModel::computeInstrLatency(MCInst) maps
    // "no information" to a 1000-cycle cap, which would swamp the ranking.
    unsigned schedClass = instructions->get(instruction.getOpcode()).getSchedClass();
    const MCSchedClassDesc *desc = model.getSchedClassDesc(schedClass);
    while (desc && desc->isValid() && desc->isVariant()) {
      const unsigned resolved = subtarget->resolveVariantSchedClass(
          schedClass, &instruction, instructions.get(), processor);
      if (!resolved)
        break;
      schedClass = resolved;
      desc = model.getSchedClassDesc(schedClass);
    }

    unsigned microOps = 1;
    double latency = 1.0;
    if (desc && desc->isValid()) {
      if (desc->NumMicroOps)
        microOps = desc->NumMicroOps;
      for (const MCWriteProcResEntry *entry = subtarget->getWriteProcResBegin(desc),
                                     *end = subtarget->getWriteProcResEnd(desc);
           entry != end; ++entry)
        if (entry->ProcResourceIdx < resourceUse.size())
          resourceUse[entry->ProcResourceIdx] += entry->ReleaseAtCycle;
      const int cycles = MCSchedModel::computeInstrLatency(*subtarget, *desc);
      if (cycles > 0)
        latency = cycles;
    }

    const StringRef opcode = printed->second.opcode;
    const StringRef operands = printed->second.operands;
    if (isStackUpdate(operands))
      lastStore.clear();
    const double issueCycle = issue;
    const double readyCycle = issueCycle + latency;
    long offset = 0;
    int width = 0;
    const bool load = stackAccess(opcode, operands, offset, width);
    if (load) {
      for (long byte = offset; byte < offset + width; ++byte) {
        if (opcode == "str" || opcode == "stp" || opcode == "stur") {
          lastStore[byte] = readyCycle;
        } else if (const auto previous = lastStore.find(byte); previous != lastStore.end()) {
          stackDelay = std::max(stackDelay, previous->second - issueCycle);
        }
      }
    }
    // The llvm-mca timeline only charged a reload that the very next
    // instruction consumed without waiting. Keep that definition: the model's
    // reload-lead trials key off it, so counting every [sp] load would both
    // inflate the term and start trials the baseline never started.
    if (load && index + 1 < assembly.words.size()) {
      const std::uint64_t nextAddress = address + 4;
      const auto consumer = assembly.instructions.find(nextAddress);
      if (consumer != assembly.instructions.end()) {
        StringRef consumerOperands = consumer->second.operands;
        const StringRef consumerOpcode = consumer->second.opcode;
        if (consumerOpcode == "ldp" || consumerOpcode == "ldnp")
          consumerOperands = consumerOperands.rsplit('[').second;
        else if (!readsFirstOperand(consumerOpcode))
          consumerOperands = consumerOperands.split(',').second;
        std::set<std::string> definitions;
        for (std::size_t begin = 0; begin < operands.size();) {
          const std::size_t end = operands.find_first_of(", ", begin);
          const StringRef token = operands.slice(begin, end);
          begin = end == StringRef::npos ? operands.size() : end + 1;
          if (!token.starts_with("[sp"))
            definitions.insert(token.str());
        }
        const std::set<std::string> uses = gprNames(consumerOperands);
        if (std::any_of(definitions.begin(), definitions.end(),
                        [&](const auto &reg) { return uses.count(reg); }))
          reloadDelay += latency / 4;
      }
    }

    totalMicroOps += microOps;
    issue += double(microOps) / dispatchWidth;
    chainEnd = std::max(chainEnd, issueCycle + latency);
  }

  // Block reciprocal throughput follows llvm-mca: the larger of the dispatch
  // bound and the busiest processor resource.
  double blockThroughput = double(totalMicroOps) / dispatchWidth;
  for (unsigned index = 0; index < resourceUse.size(); ++index) {
    if (!resourceUse[index])
      continue;
    const unsigned units = model.getProcResource(index)->NumUnits;
    if (units)
      blockThroughput = std::max(blockThroughput, resourceUse[index] / units);
  }

  cost.throughput = blockThroughput;
  cost.cycles = std::max(issue, chainEnd);
  cost.microOps = double(totalMicroOps);
  cost.stackDelay = stackDelay;
  cost.reloadDelay = reloadDelay;
  return cost;
}

namespace {

// Callee-saved registers in the Darwin AArch64 ABI, by name. x19-x28 and
// d8-d15 survive a call. x29 (frame pointer) and x30 (link register) are
// saved as infrastructure and are priced by the frame-pointer flag instead.
bool isCalleeSavedName(StringRef name) {
  char kind = name.empty() ? 0 : name.front();
  StringRef digits = name.drop_front();
  unsigned number = 0;
  if (digits.empty() || digits.getAsInteger(10, number))
    return false;
  if (kind == 'x' || kind == 'w')
    return number >= 19 && number <= 28;
  if (kind == 'd' || kind == 's' || kind == 'q' || kind == 'v')
    return number >= 8 && number <= 15;
  return false;
}

} // namespace

unsigned AArch64StaticCostModel::calleeSavedSaves(const AArch64Assembly &assembly) const {
  unsigned saves = 0;
  bool framePointer = false;
  // The prologue is a prefix: stop at the first instruction that is not a
  // stack adjustment, a return-address/frame-pointer setup, or a store to the
  // incoming stack frame. Anything later belongs to the body.
  unsigned scanned = 0;
  for (const auto &[address, printed] : assembly.instructions) {
    if (++scanned > 24)
      break;
    StringRef opcode = printed.opcode;
    StringRef operands = printed.operands;
    if (opcode == "sub" && operands.starts_with("sp, sp, #")) {
      continue;
    }
    if (opcode == "stp" || opcode == "str") {
      if (!operands.contains("[sp"))
        break;
      if (operands.starts_with("[sp")) {
        // A store through the updated stack pointer: still the prologue, but
        // not a callee-saved register save (caller-saved arguments, spilled
        // values the allocator report already counts).
        continue;
      }
      // "x28, x27, [sp, #0x30]": the operands before the bracket are the
      // registers being stored.
      StringRef registers = operands.take_front(operands.find('['));
      while (!registers.empty()) {
        auto [token, rest] = registers.split(',');
        registers = rest;
        token = token.trim();
        if (!token.empty() && isCalleeSavedName(token))
          ++saves;
      }
      continue;
    }
    if (opcode == "add" && operands.starts_with("x29, sp")) {
      framePointer = true;
      continue;
    }
    break;
  }
  return saves + (framePointer ? 1 : 0);
}

double AArch64StaticCostModel::spillPosition(ArrayRef<std::uint32_t> words,
                                             const AArch64Assembly &assembly) const {
  if (!disassembler || assembly.instructions.empty())
    return 0;
  unsigned index = 0, stores = 0;
  double sum = 0;
  const std::uint64_t base = assembly.instructions.begin()->first;
  for (std::size_t offset = 0; offset < words.size(); ++offset) {
    const std::uint64_t address = base + offset * 4;
    const auto printed = assembly.instructions.find(address);
    if (printed == assembly.instructions.end())
      break;
    const StringRef opcode = printed->second.opcode;
    const bool conditional = opcode == "cbz" || opcode == "cbnz" || opcode == "tbz" ||
                             opcode == "tbnz" || opcode.starts_with("b.");
    if (conditional)
      return stores && index ? sum / stores / index : 0;
    const StringRef operands = printed->second.operands;
    const bool store = opcode == "str" || opcode == "stp";
    if (store && operands.starts_with("w") && operands.contains("[sp")) {
      const unsigned count = opcode == "stp" ? 2 : 1;
      sum += index * count;
      stores += count;
    }
    ++index;
  }
  (void)base;
  return 0;
}

AArch64Assembly AArch64StaticCostModel::decode(ArrayRef<std::uint8_t> bytes,
                                              std::uint64_t address) const {
  AArch64Assembly assembly;
  if (!disassembler || !printer)
    return assembly;
  SmallString<128> buffer;
  const std::uint64_t limit = std::min<std::uint64_t>(bytes.size(), 384ull * 4);
  for (std::uint64_t offset = 0; offset + 4 <= limit; offset += 4) {
    const ArrayRef<std::uint8_t> window(bytes.data() + offset, 4);
    MCInst instruction;
    std::uint64_t size = 0;
    // A word that does not decode stops the stream: callers compare decoded
    // text and encodings against a baseline, so a silent gap would make a
    // broken candidate look cheaper than it is.
    if (disassembler->getInstruction(instruction, size, window, address + offset,
                                     nulls()) != MCDisassembler::Success ||
        size != 4)
      break;
    // Print straight into a reused buffer. Constructing a fresh
    // raw_string_ostream per word and copying the result twice cost ~0.5us
    // per instruction, which dominated the whole path.
    buffer.clear();
    raw_svector_ostream stream(buffer);
    printer->printInst(&instruction, 0, "", *subtarget, stream);
    const StringRef text(buffer.data(), buffer.size());
    const std::size_t first = text.find_first_not_of(" \t");
    if (first == StringRef::npos)
      continue;
    const StringRef body = text.drop_front(first);
    // Instructions without operands (ret, nop) still occupy a word. Dropping
    // them would shrink the stream and delete the terminator that callers use
    // to enumerate control flow.
    const std::size_t split = body.find_first_of(" \t");
    const StringRef mnemonic =
        split == StringRef::npos ? body : body.take_front(split);
    StringRef operands =
        split == StringRef::npos ? StringRef() : body.drop_front(split).ltrim(" \t");
    if (const std::size_t comment = operands.find(';'); comment != StringRef::npos)
      operands = operands.take_front(comment);
    operands = operands.rtrim(" \t");
    assembly.words.push_back(std::uint32_t(window[0]) | (std::uint32_t(window[1]) << 8) |
                             (std::uint32_t(window[2]) << 16) |
                             (std::uint32_t(window[3]) << 24));
    assembly.instructions.insert_or_assign(
        address + offset,
        AArch64Instruction{mnemonic.str(), operands.str()});
  }
  return assembly;
}

} // namespace llvm::project_flow
