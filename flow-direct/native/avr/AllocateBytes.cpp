#include "AVRMIR.h"
#include <algorithm>
#include <regex>
#include <set>

namespace llvm::project_flow::avr {
namespace {

bool loadByte(const std::string &opcode) { return opcode == "LDRdPtr" || opcode == "LDDRdPtrQ"; }
bool storeByte(const std::string &opcode) { return opcode == "STPtrRr" || opcode == "STDPtrQRr"; }

Function parseBytes(std::string_view document) {
  static const std::regex Pointer(R"((%\d+):(ptrregs|ptrdispregs) = COPY (\$r25r24|%\d+))");
  static const std::regex Opcode(R"((?:(%\d+):(?:gpr8|ld8) = )?(\w+) (.*))");
  auto parsed = readBody(document, false);
  auto &function = parsed.function;
  std::map<std::string, std::string> pointers;
  std::map<std::string, int> values;
  for (const auto &line : parsed.lines) {
    const auto [code, annotation] = instructionParts(line);
    std::smatch match;
    if (std::regex_match(code, match, Pointer)) {
      const auto id = match[1].str();
      const auto kind = match[2].str();
      const auto source = match[3].str();
      expect(!pointers.count(id), "duplicate AVR byte pointer");
      if (kind == "ptrregs")
        expect(pointers.empty() && source == "$r25r24", "unsupported AVR input pointer");
      else
        expect(pointers.count(source) && pointers.at(source) == "ptrregs", "unsupported pointer copy");
      pointers[id] = kind;
      continue;
    }
    expect(std::regex_match(code, match, Opcode), "unsupported AVR byte instruction: " + line);
    const std::string destination = match[1];
    Instruction operation(match[2]);
    const auto &op = operation.opcode;
    const auto args = split(match[3].str(), ", ");
    if (loadByte(op) || storeByte(op)) {
      const bool load = loadByte(op);
      const bool displacement = op == "LDDRdPtrQ" || op == "STDPtrQRr";
      expect(args.size() == 1u + displacement + !load && pointers.count(args[0]) &&
             load == !destination.empty(), "unsupported byte memory instruction: " + line);
      if (displacement) {
        expect(pointers.at(args[0]) == "ptrdispregs", "displacement-capable pointer required");
        operation.immediate = integer(args[1]);
        expect(*operation.immediate >= 0 && *operation.immediate <= 63, "invalid Z displacement");
      }
      if (!load)
        operation.reads = {getValue(values, args.back())};
    } else if ((byteCommutative(op) || byteImmediate(op)) && args.size() == 3 &&
               destination == args[0] && args[2] == "implicit-def dead $sreg") {
      operation.reads = {getValue(values, args[0])};
      if (byteImmediate(op)) {
        operation.immediate = integer(args[1]);
        expect(*operation.immediate >= 0 && *operation.immediate <= (op == "ASRBNRd" ? 7 : 255),
               "unsupported AVR byte immediate");
      } else {
        operation.reads.push_back(getValue(values, args[1]));
      }
    } else if (op == "COPY" && !destination.empty() && args.size() == 1) {
      operation.reads = {getValue(values, args[0])};
    } else {
      throw std::invalid_argument("unsupported byte opcode: " + line);
    }
    if (!destination.empty()) {
      auto value = static_cast<int>(function.operations.size());
      values[destination] = value;
      operation.writes = {value};
    }
    operation.annotation = annotation;
    function.operations.push_back(std::move(operation));
  }
  std::set<std::string> classes;
  for (const auto &[name, regClass] : pointers)
    classes.insert(regClass);
  expect(!function.operations.empty() && classes == std::set<std::string>{"ptrregs", "ptrdispregs"},
         "expected the shared AVR byte pointer");
  return std::move(function);
}

std::vector<int> bytePool(const Function &function) {
  // Both pointer classes share Z, leaving X available to the data pool.
  std::vector<int> pool{24, 25, 18, 19, 20, 21, 22, 23, 26, 27};
  for (int reg = 2; reg < 18; ++reg)
    pool.push_back(reg);
  std::set<int> live;
  std::size_t peak = 0;
  for (auto it = function.operations.rbegin(); it != function.operations.rend(); ++it) {
    live.insert(it->writes.begin(), it->writes.end());
    peak = std::max(peak, live.size());
    for (int value : it->writes)
      live.erase(value);
    live.insert(it->reads.begin(), it->reads.end());
    peak = std::max(peak, live.size());
  }
  if (peak <= pool.size() + 2)
    pool.insert(pool.end(), {28, 29});
  return pool;
}

} // namespace

std::string allocateBytes(std::string_view document) {
  const auto function = parseBytes(document);
  const auto pool = bytePool(function);
  auto live = plan(function.operations, pool.size());
  color(function, live, pool, 1);

  std::vector<std::vector<std::string>> before(function.operations.size()), after(before.size());
  int slots = 0;
  for (int value : live.valueOrder) {
    const auto &chain = live.chains.at(value);
    if (chain.size() < 2)
      continue;
    const int slot = slots++;
    const auto &first = live.segments[chain.front()];
    const auto end = first.phases.back();
    (end % 2 ? after : before)[end / 2].push_back(spillStore(slot, regByte(first.home), 1));
    for (auto it = chain.begin() + 1; it != chain.end(); ++it) {
      const auto &segment = live.segments[*it];
      before[segment.phases.front() / 2].push_back(spillLoad(slot, regByte(segment.home), 1));
    }
  }

  const auto z = regPair(30);
  std::vector<std::string> code{z + " = COPY $r25r24"};
  for (unsigned i = 0; i < function.operations.size(); ++i) {
    const auto &op = function.operations[i];
    code.insert(code.end(), before[i].begin(), before[i].end());
    std::vector<std::string> sources;
    for (int value : op.reads)
      sources.push_back(regByte(live.home(2 * i, value)));
    const auto dst = op.writes.empty() ? std::string() : regByte(live.home(2 * i + 1, op.writes[0]));
    if (byteCommutative(op.opcode) || byteImmediate(op.opcode) || op.opcode == "COPY") {
      if (byteCommutative(op.opcode) && dst == sources[1])
        std::swap(sources[0], sources[1]);
      if (dst != sources[0])
        code.push_back(dst + " = COPY " + sources[0]);
      if (op.opcode != "COPY") {
        const auto operand = byteImmediate(op.opcode) ? std::to_string(*op.immediate) : sources[1];
        code.push_back(dst + " = " + op.opcode + ' ' + dst + ", " + operand + ", implicit-def dead $sreg");
      }
    } else {
      std::vector<std::string> args{z};
      if (op.immediate)
        args.push_back(std::to_string(*op.immediate));
      args.insert(args.end(), sources.begin(), sources.end());
      code.push_back((dst.empty() ? "" : dst + " = ") + op.opcode + ' ' + join(args) +
                     (op.annotation.empty() ? "" : " :: " + op.annotation));
    }
    code.insert(code.end(), after[i].begin(), after[i].end());
  }
  return writeBody(function, slots, 1, std::move(code));
}

} // namespace llvm::project_flow::avr
