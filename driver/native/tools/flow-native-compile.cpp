#include "AArch64Placement.h"
#include "ToolProcess.h"
#include "../avr/AVRMIR.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cstring>
#include <regex>
#include <sstream>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <vector>

using namespace llvm;
using namespace llvm::project_flow;
namespace fs = std::filesystem;

namespace {

struct Target {
  std::string triple;
  std::vector<std::string> clang;
  std::vector<std::string> llc;
  std::vector<std::string> allocation;
  // True for the macOS triples. It selects the SDK sysroot and keeps the
  // hosted libc builtins enabled.
  bool hosted = false;
  // True for the bare-metal targets, where there is no C library to call into.
  // Hosted triples must not set it: it turns builtins such as fabs or pow into
  // libcalls, which then need -lm that the test harness does not pass.
  bool freestanding = false;
};

Target targetOptions(StringRef name) {
  if (name == "amd64")
    // Debian links PIE by default, so an object built without -fPIE cannot be
    // linked into an executable there.
    return {"x86_64-unknown-linux-gnu",
        {"-march=x86-64-v3", "-fomit-frame-pointer", "-fPIE"},
        {"-mcpu=x86-64-v3", "-relocation-model=pic"},
        {"-flow-ra-local-order", "-flow-ra-repair", "-flow-ra-stable-load",
        "-flow-ra-copy-cost", "-flow-ra-target-priority", "-flow-ra-evict-retry",
        "-flow-ra-gap-stable-load", "-flow-ra-encoding-cost", "-flow-ra-undef-ready"}};
  // The LNT suite for amd64 has to run somewhere. On an Apple host that means a
  // Darwin x86_64 triple executed under Rosetta, whose baseline is the SSE2
  // x86-64 ISA: Rosetta does not implement AVX, so an x86-64-v3 binary traps.
  if (name == "apple-amd64")
    return {"x86_64-apple-macos11", {"-march=x86-64"}, {"-mcpu=generic"},
        {"-flow-ra-local-order", "-flow-ra-repair", "-flow-ra-stable-load",
        "-flow-ra-copy-cost", "-flow-ra-target-priority", "-flow-ra-evict-retry",
        "-flow-ra-gap-stable-load", "-flow-ra-encoding-cost", "-flow-ra-undef-ready"},
        true};
  if (name == "uno")
    return {"avr", {"-mmcu=atmega328p"}, {"-mcpu=atmega328p"}, {}, false, true};
  if (name == "cortex-m33")
    return {"thumbv8m.main-none-eabi", {"-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft", "-fomit-frame-pointer"},
            {"-mcpu=cortex-m33"},
            {"-flow-ra-thumb16", "-flow-ra-thumb-low-loop-carried", "-flow-ra-local-order",
             "-flow-ra-target-priority", "-flow-ra-evict-retry", "-flow-ra-copy-cost",
             "-flow-ra-repair", "-flow-ra-retain-spill-reloads",
             "-flow-ra-price-thumb-immediates", "-flow-ra-price-thumb-address-windows",
             "-flow-ra-weight-thumb-encodings",
             "-flow-ra-forward-spill-stores", "-flow-ra-restore-stable-spill-sources",
             "-flow-ra-forward-spill-aliases", "-flow-ra-forward-tied-spills",
             "-flow-ra-drop-overwritten-spills",
             "-flow-ra-loop-address-remat", "-flow-ra-loop-literal-remat",
             "-flow-ra-hoist-loop-recoveries", "-flow-ra-loop-retain-reloads",
             "-flow-ra-cache-mutable-loop-spills", "-flow-ra-write-back-loop-spills",
             "-flow-ra-stable-load", "-flow-ra-recolor-reload-windows"},
            false, true};
  if (name == "esp32c6")
    return {"riscv32-unknown-elf", {"-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"},
        {"-mattr=+m,+a,+c,+zicsr,+zifencei", "-target-abi=ilp32", "-riscv-rvv-regalloc=basic"},
        {"-flow-ra-loop-residency", "-flow-ra-local-order", "-flow-ra-target-priority",
         "-flow-ra-evict-retry", "-flow-ra-copy-cost", "-flow-ra-repair",
         "-flow-ra-loop-defer-all-hot-spills", "-flow-ra-loop-group-distance=48",
         "-flow-ra-loop-reload-lead=1", "-flow-ra-loop-source-reload",
         "-flow-ra-loop-retain-reloads", "-flow-ra-loop-address-remat",
         "-flow-ra-loop-literal-remat", "-flow-ra-hoist-loop-recoveries",
         "-flow-ra-cache-mutable-loop-spills", "-flow-ra-write-back-loop-spills",
         "-flow-ra-retain-spill-reloads", "-flow-ra-stable-load",
         "-flow-ra-recolor-reload-windows", "-flow-ra-encoding-cost"}};
  if (name == "riscv64")
    return {"riscv64-unknown-elf", {"-march=rv64gc", "-mabi=lp64d", "-mcmodel=medany"},
            {"-mattr=+m,+a,+f,+d,+c,+zicsr,+zifencei", "-target-abi=lp64d", "-riscv-rvv-regalloc=basic"}, {}};
  if (name == "apple-m1" || name == "apple-m2" || name == "apple-m3" || name == "apple-m4") {
    const auto cpu = "-mcpu=" + name.str();
    return {"arm64-apple-macos11", {cpu}, {cpu}, {"-flow-ra-arm64-costs"}, true};
  }
  throw std::invalid_argument("unknown compilation target: " + name.str());
}

bool objectFlag(StringRef option) {
  return option != "-E" && option != "-S" && option != "-emit-llvm" &&
         option != "-fsyntax-only" && option != "-M" && option != "-MM";
}

// The frontend needs to know the input language explicitly: the driver sets
// -target itself, so clang never guesses from the host triple, and -x c would
// reject every C++ header.
struct Frontend {
  std::string driver;
  std::string language;
};

Frontend frontend(const fs::path &source) {
  const auto extension = StringRef(source.extension().string()).lower();
  if (extension == ".cpp" || extension == ".cc" || extension == ".cxx" ||
      extension == ".c++" || extension == ".ii" || extension == ".mm" ||
      extension == ".m")
    return {"clang++", "c++"};
  return {"clang", "c"};
}

bool needsPressurePass(StringRef ir) {
  return ir.contains("\n  br i1 ") && ir.count(" = load i") > 15;
}

void checkScalarABI(const std::string &ir, StringRef target) {
  const std::regex features("\"target-features\"=\"([^\"]*)\"");
  const std::regex vectors(R"((^|,)\+(v|zv[^,]*)(,|$))");
  for (std::sregex_iterator i(ir.begin(), ir.end(), features), end; i != end; ++i)
    if (std::regex_search((*i)[1].str(), vectors))
      throw std::invalid_argument(target.str() + " requires the scalar RISC-V ABI");
}

void avrIncludes(std::vector<std::string> &options, const fs::path &scratch) {
  if (const char *root = std::getenv("FLOW_SYSROOT")) {
    const auto include = fs::path(root) / "include";
    if (!fs::is_directory(include))
      throw std::invalid_argument("missing AVR include directory: " + include.string());
    auto search = include.string();
    if (const char *before = std::getenv("C_INCLUDE_PATH"); before && *before)
      search += ':' + std::string(before);
    if (setenv("C_INCLUDE_PATH", search.c_str(), 1) != 0)
      throw std::runtime_error("cannot set the AVR include search path");
  }
  std::vector<fs::path> candidates{"/usr/lib/avr/include", "/opt/homebrew/opt/avr-gcc/avr/include"};
  if (const auto gcc = sys::findProgramByName("avr-gcc")) {
    const auto sysrootText = runTool({*gcc, "-print-sysroot"}, scratch, {}, true);
    const auto triple = runTool({*gcc, "-dumpmachine"}, scratch, {}, true);
    const fs::path sysroot(StringRef(sysrootText).trim().str());
    if (sysroot.is_absolute())
      candidates.push_back(sysroot / "include");
    candidates.push_back(fs::canonical(*gcc).parent_path().parent_path() / StringRef(triple).trim().str() / "include");
  }
  const auto found = std::find_if(candidates.begin(), candidates.end(), [](const auto &path) {
    return fs::is_directory(path);
  });
  if (found != candidates.end())
    options.insert(options.end(), {"-isystem", found->string()});
}

// Names of the machine functions in a MIR module, in order.
std::vector<std::string> mirFunctionNames(const std::string &text) {
  static const std::regex Name(R"(^name:[ \t]*(\S+))", std::regex_constants::multiline);
  std::vector<std::string> names;
  for (auto it = std::sregex_iterator(text.begin(), text.end(), Name);
       it != std::sregex_iterator(); ++it)
    names.push_back((*it)[1].str());
  return names;
}

// Split the module MIR into its leading header and one document per function.
void splitMir(const std::string &text, std::string &header,
              std::vector<std::string> &documents) {
  static const std::regex Document(R"(^---[ \t]*\n(?=name:))",
                                   std::regex_constants::multiline);
  auto first = std::sregex_iterator(text.begin(), text.end(), Document);
  const auto last = std::sregex_iterator();
  if (first == last)
    return;
  header = text.substr(0, first->position());
  for (auto it = first; it != last; ++it) {
    const auto start = it->position() + it->length();
    auto next = it;
    ++next;
    const auto stop = next == last ? text.size() : next->position();
    documents.push_back(text.substr(start, stop - start));
  }
}

// The "--- |" document in a MIR header embeds the input IR with two spaces of
// indentation; strip exactly that much so it can be re-parsed as IR.
std::string deindentIrDocument(const std::string &header) {
  const auto marker = header.find("--- |");
  if (marker == std::string::npos)
    return header;
  std::istringstream stream(header.substr(marker));
  std::string line;
  std::string text;
  bool first = true;
  while (std::getline(stream, line)) {
    if (first) {
      first = false;
      continue;
    }
    if (line == "...")
      break;
    if (line.rfind("  ", 0) == 0)
      line.erase(0, 2);
    text += line + "\n";
  }
  return text;
}

// Rebuild an IR module keeping only the named function definitions. Global
// definitions are dropped because they are emitted by the ordinary object, and
// every other declaration, attribute and metadata node is preserved verbatim.
std::string keepOnlyFunctions(const std::string &ir, const std::vector<std::string> &keep) {
  std::istringstream stream(ir);
  std::string line;
  std::string out;
  bool skipping = false;
  while (std::getline(stream, line)) {
    std::smatch match;
    static const std::regex Define(R"(^define [^\n]*@(\w+)\s*\()");
    if (std::regex_search(line, match, Define)) {
      skipping = std::find(keep.begin(), keep.end(), match[1].str()) == keep.end();
      if (!skipping)
        out += line + "\n";
      continue;
    }
    if (skipping) {
      if (line == "}")
        skipping = false;
      continue;
    }
    if (!line.empty() && line[0] == '@')
      continue;
    out += line + "\n";
  }
  return out;
}

// Replace the definitions of the named functions with declarations so the
// ordinary object carries the module globals without the code the model owns.
std::string demoteToDeclarations(const std::string &ir, const std::vector<std::string> &names) {
  std::istringstream stream(ir);
  std::string line;
  std::string out;
  bool dropping = false;
  while (std::getline(stream, line)) {
    if (dropping) {
      if (line == "}")
        dropping = false;
      continue;
    }
    std::smatch match;
    static const std::regex Define(R"(^define [^\n]*@(\w+)\s*\()");
    if (std::regex_search(line, match, Define) &&
        std::find(names.begin(), names.end(), match[1].str()) != names.end()) {
      line.replace(0, 6, "declare");
      for (const char *storage : {" dso_local", " local_unnamed_addr"}) {
        const auto at = line.find(storage, 7);
        if (at != std::string::npos)
          line.erase(at, std::strlen(storage));
      }
      if (!line.empty() && line.back() == '{')
        line.pop_back();
      while (!line.empty() && line.back() == ' ')
        line.pop_back();
      out += line + "\n";
      dropping = true;
      continue;
    }
    out += line + "\n";
  }
  return out;
}

void allocateUno(const std::vector<std::string> &backend, const fs::path &ir,
                 const fs::path &object, StringRef plugin) {
  const auto scratch = ir.parent_path();
  const auto pre = scratch / "pre.mir";
  auto command = backend;
  command.insert(command.end(), {"-stop-before=greedy", ir.string(), "-o", pre.string()});
  runTool(command, scratch, {}, true);

  // Anything the AVR model does not plan falls back to the stock greedy
  // allocator, so the worst case is exactly the toolchain default.
  const auto greedyPass = [&](const fs::path &input, const fs::path &output) {
    auto pass = backend;
    pass.insert(pass.end(), {"-regalloc=greedy", "-filetype=obj", input.string(), "-o",
                             output.string()});
    runTool(pass, scratch, {}, false);
  };

  if (!fs::is_regular_file(pre)) {
    greedyPass(ir, object);
    return;
  }
  const std::string text = readFile(pre);
  std::string header;
  std::vector<std::string> documents;
  splitMir(text, header, documents);
  if (documents.empty()) {
    greedyPass(ir, object);
    return;
  }
  const auto names = mirFunctionNames(text);

  std::vector<std::string> planned;
  std::vector<std::string> plannedNames;
  std::vector<std::size_t> rejectedIndex;
  for (std::size_t i = 0; i < documents.size(); ++i) {
    if (auto plannedText = avr::allocateSingle(documents[i])) {
      planned.push_back(*plannedText);
      plannedNames.push_back(i < names.size() ? names[i] : std::string());
    } else {
      rejectedIndex.push_back(i);
    }
  }
  if (planned.empty()) {
    greedyPass(ir, object);
    return;
  }

  // A MIR round trip re-runs code generation for the whole module, so a MIR
  // document that the model did not plan cannot simply be passed through: it
  // would be re-emitted with different code. Instead the accepted functions are
  // emitted from a trimmed IR module and the rejected ones by the stock greedy
  // pipeline from the full module with the accepted bodies demoted to
  // declarations. Both objects are then partially linked.
  const std::string irText = deindentIrDocument(header);
  writeFile(scratch / "planned.ll", keepOnlyFunctions(irText, plannedNames));
  {
    auto docCommand = backend;
    docCommand.insert(docCommand.end(),
                      {"-stop-before=greedy", (scratch / "planned.ll").string(),
                       "-o", (scratch / "planned.mir").string()});
    runTool(docCommand, scratch, {}, true);
    std::string plannedHeader;
    std::vector<std::string> plannedDocuments;
    splitMir(readFile(scratch / "planned.mir"), plannedHeader, plannedDocuments);

    std::string body;
    for (const auto &document : planned)
      body += "---\n" + document;
    writeFile(scratch / "flow.mir", plannedHeader + body);
    auto mirCommand = backend;
    mirCommand.insert(mirCommand.end(),
                      {"-start-after=virt-reg-rewriter", "-filetype=obj",
                       (scratch / "flow.mir").string(), "-o",
                       (scratch / "planned.o").string()});
    runTool(mirCommand, scratch, {}, true);
  }
  if (plannedNames.size() == names.size()) {
    fs::rename(scratch / "planned.o", object);
    return;
  }

  writeFile(scratch / "ordinary.ll", demoteToDeclarations(irText, plannedNames));
  greedyPass(scratch / "ordinary.ll", scratch / "ordinary.o");

  std::vector<std::string> linkCommand;
  if (const char *explicitLinker = std::getenv("FLOW_AVR_LD_LLD")) {
    linkCommand = {explicitLinker};
  } else if (auto found = sys::findProgramByName("ld.lld")) {
    linkCommand = {*found};
  } else {
    // The SDK as shipped here omits ld.lld, but a sibling toolchain usually has
    // it. Look next to the llc that is already being driven.
    const fs::path sibling = fs::path(backend.front()).parent_path() / "ld.lld";
    if (fs::is_regular_file(sibling))
      linkCommand = {sibling.string()};
  }
  if (linkCommand.empty()) {
    // No partial linker: keep the stock allocator for the whole module rather
    // than emit code the model did not improve.
    auto stock = backend;
    stock.insert(stock.end(), {"-regalloc=greedy", "-filetype=obj", ir.string(),
                              "-o", object.string()});
    runTool(stock, scratch, {}, false);
    return;
  }
  linkCommand.push_back("-r");
  linkCommand.push_back((scratch / "planned.o").string());
  linkCommand.push_back((scratch / "ordinary.o").string());
  linkCommand.insert(linkCommand.end(), {"-o", object.string()});
  runTool(linkCommand, scratch, {}, true);
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 5) {
    errs() << "usage: flow-native-compile LLVM_PREFIX FLOW_PLUGIN PRESSURE_PLUGIN SOURCE [target] [-o FILE] [clang flags]\n";
    return 2;
  }
  try {
    const fs::path tools = fs::canonical(argv[1]) / "bin";
    const std::string plugin = fs::canonical(argv[2]).string();
    const StringRef pressure = argv[3];
    const fs::path source = fs::canonical(argv[4]);
    if (!fs::is_regular_file(source))
      throw std::invalid_argument("expected a source file");
    int position = 5;
    std::string name = "amd64";
    if (position < argc && !StringRef(argv[position]).starts_with("-"))
      name = StringRef(argv[position++]).lower();
    const std::map<std::string, std::string> aliases{{"x86-64-v3", "amd64"}, {"atmega328p", "uno"},
        {"uno-r3", "uno"}, {"arduino-uno-r3", "uno"}, {"stm32h533", "cortex-m33"},
        {"h533", "cortex-m33"}, {"esp32-c6", "esp32c6"}, {"amd64-darwin", "apple-amd64"},
        {"x86_64-apple", "apple-amd64"}};
    if (const auto found = aliases.find(name); found != aliases.end())
      name = found->second;
    const auto target = targetOptions(name);
    // Hosted targets keep the SDK headers usable; only the Apple-silicon names
    // get the AArch64 placement sweep, which models that ISA's cost table.
    const bool hosted = target.hosted;
    const bool appleSilicon = StringRef(name).starts_with("apple-m");
    fs::path output = source.parent_path() / (source.stem().string() + "." + name + ".o");
    const auto language = frontend(source);
    std::vector<std::string> defaults{(tools / language.driver).string(), "-x", language.language,
        "-target", target.triple};
    defaults.insert(defaults.end(), target.clang.begin(), target.clang.end());
    std::vector<std::string> extras;
    while (position < argc) {
      StringRef option(argv[position++]);
      if (option == "--")
        continue;
      if (option.consume_front("-o") && !option.starts_with("pt")) {
        if (option.empty() && position == argc)
          throw std::invalid_argument("missing output file path");
        output = fs::absolute(option.empty() ? argv[position++] : option.str());
      } else if (!objectFlag(argv[position - 1])) {
        throw std::invalid_argument("this driver emits an object file");
      } else {
        extras.emplace_back(argv[position - 1]);
      }
    }
    if (fs::weakly_canonical(output) == source)
      throw std::invalid_argument("input and output would have the same name");
    ScratchDirectory temp(output.parent_path(), "flow-compile");
    const auto scratch = temp.path();
    if (name == "uno") {
      if (StringRef(source.extension().string()).lower() != ".c")
        throw std::invalid_argument("expected a C source file for AVR");
      avrIncludes(defaults, scratch);
    } else if (const char *sysroot = std::getenv("FLOW_SYSROOT")) {
      defaults.insert(defaults.end(), {"--sysroot", sysroot});
    }
#ifdef __APPLE__
    else if (hosted) {
      const auto sysroot = runTool({"xcrun", "--sdk", "macosx", "--show-sdk-path"}, scratch, {}, true);
      defaults.insert(defaults.end(), {"-isysroot", StringRef(sysroot).trim().str()});
    }
#endif
    defaults.insert(defaults.end(), {"-O3"});
    // Freestanding belongs to the bare-metal targets only. On a hosted triple it
    // disables the builtin library functions the headers rely on (fabs, pow,
    // memcpy, ...), so math intrinsics become libcalls that need -lm. In C++ it
    // additionally makes clang treat `main` as an ordinary function and emit
    // `_Z4mainv`, which no runtime start file can find.
    if ((target.freestanding || getenv("FLOW_FORCE_FREESTANDING")) &&
        language.language == "c")
      defaults.push_back("-ffreestanding");
    defaults.insert(defaults.end(), {"-ffunction-sections", "-fdata-sections"});
    defaults.insert(defaults.end(), extras.begin(), extras.end());
    auto ir = scratch / "module.ll";
    defaults.insert(defaults.end(), {"-S", "-emit-llvm", source.string(), "-o", ir.string()});
    runTool(defaults, scratch);
    if (name == "amd64" && needsPressurePass(readFile(ir))) {
      if (pressure == "-")
        throw std::invalid_argument("the AMD64 pressure pass plugin is required for this input");
      const auto candidate = scratch / "pressure.ll";
      const auto report = scratch / "placements.jsonl";
      runTool({(tools / "opt").string(), "-load-pass-plugin=" + pressure.str(),
               "-flow-pressure-report=" + report.string(), "-passes=flow-pressure-schedule", "-verify-each",
               "-S", ir.string(), "-o", candidate.string()}, scratch, pressure);
      if (fs::is_regular_file(report))
        ir = candidate;
    }
    if (StringRef(target.triple).starts_with("riscv"))
      checkScalarABI(readFile(ir), name);
    std::vector<std::string> backend{(tools / "llc").string(), "-O3", "-verify-machineinstrs", "-function-sections", "-data-sections"};
    backend.insert(backend.end(), target.llc.begin(), target.llc.end());
    const auto object = scratch / "module.o";
    if (name == "uno") {
      allocateUno(backend, ir, object, plugin);
    } else {
      backend.emplace_back("-regalloc=project-flow");
      // The Cortex-M33 campaign measured the deferred gap plan as a net loss on
      // this board (BEEBS: 1.09% -> 0.53% cycle overhead, 0.93% -> -0.09% code),
      // so Thumb keeps the allocation-time placement instead.
      if (name != "cortex-m33")
        backend.emplace_back("-flow-ra-commit-gaps");
      backend.insert(backend.end(), target.allocation.begin(), target.allocation.end());
      if (appleSilicon) {
        allocateAArch64(backend, plugin, name, ir, object);
      } else {
        backend.insert(backend.end(), {"-filetype=obj", ir.string(), "-o", object.string()});
        runTool(backend, scratch, plugin);
      }
    }
    fs::rename(object, output);
    outs() << output.string() << '\n';
  } catch (const std::exception &error) {
    errs() << error.what() << '\n';
    return 1;
  }
  return 0;
}
