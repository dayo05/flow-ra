#include "AArch64AssemblyCost.h"
#include "llvm/Support/JSON.h"
#include <algorithm>
#include <numeric>
#include <regex>
#include <set>
#include <stdexcept>

using namespace llvm;

namespace llvm::project_flow {
namespace {

const std::regex Encoded(R"(^ +([0-9a-f]+): ([0-9a-f]{8})[ \t]+([a-z0-9.]+)[ \t]*(.*)$)");
const std::regex Target(R"(0x([0-9a-f]+)\s*<)");
const std::regex Stack(R"((str|stp|ldr|ldp) ([wx])(?:\d+|zr), (?:[wx](?:\d+|zr), )?\[sp(?:, #(-?(?:0x[0-9a-f]+|\d+)))?\])");
const std::regex StackUpdate(R"(^\w+ sp,|\[sp[^\]]*\](?:!|,))");
const std::regex GPR(R"(\b[wx](\d+)\b)");

bool conditional(StringRef op) {
  return op == "cbz" || op == "cbnz" || op == "tbz" || op == "tbnz" || op.starts_with("b.");
}

bool readsFirst(StringRef op) {
  return op == "cbz" || op == "cbnz" || op == "tbz" || op == "tbnz" || op == "cmp" ||
         op == "cmn" || op == "tst" || op == "str" || op == "stp" || op == "stur" || op == "movk";
}

const json::Object &object(const json::Value &value) {
  if (const auto *result = value.getAsObject())
    return *result;
  throw std::invalid_argument("expected an llvm-mca object");
}

const json::Object &subobject(const json::Object &value, StringRef field) {
  if (const auto *result = value.getObject(field))
    return *result;
  throw std::invalid_argument("missing llvm-mca object");
}

const json::Array &array(const json::Object &value, StringRef field) {
  if (const auto *result = value.getArray(field))
    return *result;
  throw std::invalid_argument("missing llvm-mca array");
}

double number(const json::Object &value, StringRef field) {
  if (const auto result = value.getNumber(field))
    return *result;
  throw std::invalid_argument("missing llvm-mca number");
}

std::set<std::string> registers(const std::string &operands) {
  std::set<std::string> values;
  for (std::sregex_iterator it(operands.begin(), operands.end(), GPR), end; it != end; ++it)
    values.insert((*it)[1].str());
  return values;
}

std::pair<double, double> delays(const std::vector<std::string> &path, const json::Array &timeline) {
  if (path.size() != timeline.size())
    throw std::invalid_argument("incomplete instruction timeline");
  std::map<long, double> lastStore;
  double stackDelay = 0, reloadDelay = 0;
  for (unsigned i = 0; i < path.size(); ++i) {
    const auto &instruction = path[i];
    if (std::regex_search(instruction, StackUpdate))
      lastStore.clear();
    std::smatch memory;
    if (!std::regex_match(instruction, memory, Stack))
      continue;
    const std::string opcode = memory[1];
    const long offset = memory[3].matched ? std::stol(memory[3], nullptr, 0) : 0;
    const int width = (memory[2] == "w" ? 4 : 8) * (opcode.back() == 'p' ? 2 : 1);
    const auto &timing = object(timeline[i]);
    const double issue = number(timing, "CycleIssued");
    const double ready = number(timing, "CycleExecuted");
    for (long byte = offset; byte < offset + width; ++byte) {
      if (StringRef(opcode).starts_with("st"))
        lastStore[byte] = ready;
      else if (const auto previous = lastStore.find(byte); previous != lastStore.end())
        stackDelay = std::max(stackDelay, previous->second - issue);
    }
    if (!StringRef(opcode).starts_with("ld") || i + 1 == path.size())
      continue;
    auto [consumer, operands] = StringRef(path[i + 1]).split(' ');
    if (consumer == "ldp" || consumer == "ldnp")
      operands = operands.rsplit('[').second;
    else if (!readsFirst(consumer))
      operands = operands.split(',').second;
    const auto definitions = registers(StringRef(instruction).split('[').first.str());
    const auto uses = registers(operands.str());
    if (std::any_of(definitions.begin(), definitions.end(), [&](const auto &reg) { return uses.count(reg); }) &&
        number(object(timeline[i + 1]), "CycleReady") == ready)
      reloadDelay += (ready - issue) / 4;
  }
  return {stackDelay, reloadDelay};
}

} // namespace

AArch64Assembly parseAArch64Assembly(StringRef text) {
  AArch64Assembly assembly;
  while (!text.empty()) {
    auto [line, rest] = text.split('\n');
    text = rest;
    const std::string row = line.str();
    std::smatch match;
    if (!std::regex_match(row, match, Encoded))
      continue;
    auto address = std::stoull(match[1], nullptr, 16);
    assembly.words.push_back(std::stoul(match[2], nullptr, 16));
    const std::string operands = match[4];
    assembly.instructions.insert_or_assign(address, AArch64Instruction{
        match[3], StringRef(operands).split(';').first.trim().str()});
  }
  if (assembly.words.empty() || assembly.words.size() > 384)
    throw std::invalid_argument("unsupported instruction stream");
  return assembly;
}

std::vector<std::vector<std::string>> enumerateAArch64Paths(const AArch64Assembly &assembly) {
  struct State {
    std::uint64_t address;
    std::vector<std::string> sequence;
    std::set<std::uint64_t> visited;
  };
  std::vector<State> pending{{assembly.instructions.begin()->first, {}, {}}};
  std::vector<std::vector<std::string>> paths;
  while (!pending.empty()) {
    State state = std::move(pending.back());
    pending.pop_back();
    while (true) {
      auto inst = assembly.instructions.find(state.address);
      if (inst == assembly.instructions.end() || !state.visited.insert(state.address).second)
        throw std::invalid_argument("cyclic or incomplete control flow");
      const auto &op = inst->second.opcode;
      const auto &operands = inst->second.operands;
      if (op == "ret") {
        state.sequence.emplace_back("ret");
        paths.push_back(std::move(state.sequence));
        break;
      }
      if (op == "b" || conditional(op)) {
        std::smatch target;
        if (!std::regex_search(operands, target, Target))
          throw std::invalid_argument("unresolved local branch");
        if (conditional(op)) {
          state.sequence.push_back(op + " " + operands.substr(0, target.position()) + "#0");
          if (paths.size() + pending.size() + 2 > 8)
            throw std::invalid_argument("too many control-flow paths");
          pending.push_back({state.address + 4, state.sequence, state.visited});
        } else {
          state.sequence.emplace_back("b #0");
        }
        state.address = std::stoull(target[1], nullptr, 16);
        continue;
      }
      if (op == "bl" || op == "br" || StringRef(op).starts_with("bra") || StringRef(op).starts_with("blr"))
        throw std::invalid_argument("unresolved indirect flow");
      state.sequence.push_back(op + " " + operands);
      state.address += 4;
    }
  }
  return paths;
}

std::string aarch64MCAInput(const std::vector<std::vector<std::string>> &paths) {
  std::string text;
  for (unsigned i = 0; i < paths.size(); ++i) {
    text += "# LLVM-MCA-BEGIN path" + std::to_string(i) + '\n';
    for (const auto &instruction : paths[i])
      text += instruction + '\n';
    text += "# LLVM-MCA-END\n";
  }
  return text;
}

AArch64AssemblyCost readAArch64MCACost(const std::vector<std::vector<std::string>> &paths, StringRef report) {
  auto result = json::parse(report);
  if (!result) {
    consumeError(result.takeError());
    throw std::invalid_argument("invalid llvm-mca JSON output");
  }
  const auto &regions = array(object(*result), "CodeRegions");
  if (paths.empty() || regions.size() != paths.size())
    throw std::invalid_argument("incomplete instruction model");
  AArch64AssemblyCost cost{};
  for (unsigned i = 0; i < paths.size(); ++i) {
    const auto &region = object(regions[i]);
    const auto &summary = subobject(region, "SummaryView");
    cost.throughput += number(summary, "BlockRThroughput");
    cost.cycles += number(summary, "TotalCycles");
    cost.microOps += number(summary, "TotaluOps");
    const auto [stack, reload] = delays(paths[i], array(subobject(region, "TimelineView"), "TimelineInfo"));
    cost.stackDelay += stack;
    cost.reloadDelay += reload;
  }
  const double count = paths.size();
  return {cost.throughput / count, cost.cycles / count, cost.microOps / count,
          cost.stackDelay / count, cost.reloadDelay / count};
}

double aarch64SpillPosition(const AArch64Assembly &assembly) {
  unsigned index = 0, stores = 0;
  double sum = 0;
  for (const auto &[address, inst] : assembly.instructions) {
    if (conditional(inst.opcode))
      return stores && index ? sum / stores / index : 0;
    StringRef operands(inst.operands);
    if ((inst.opcode == "str" || inst.opcode == "stp") && operands.starts_with("w") && operands.contains("[sp")) {
      const unsigned count = inst.opcode == "stp" ? 2 : 1;
      sum += index * count;
      stores += count;
    }
    ++index;
  }
  return 0;
}

} // namespace llvm::project_flow
