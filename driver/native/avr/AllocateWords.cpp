#include "AVRMIR.h"
#include <algorithm>
#include <regex>
#include <tuple>

namespace llvm::project_flow::avr {
namespace {

bool loadWord(const std::string &op) { return op == "LDDWRdPtrQ" || op == "LDWRdPtr"; }
bool storeWord(const std::string &op) { return op == "STDWPtrQRr" || op == "STWPtrRr"; }

Function parseWords(std::string_view document) {
  static const std::regex Copy(R"((%\d+):(?:dregs|dldregs|ptrdispregs) = COPY (\S+))");
  static const std::regex PointerOffset(R"((%\d+):dldregs = (?:nuw )?SUBIWRdK (%\d+), (-?\d+), implicit-def dead \$sreg)");
  static const std::regex Opcode(R"((?:(?:early-clobber )?(%\d+):(?:dregs|dregsnoz) = )?(\w+) (.*))");
  static const std::regex Carry(R"(implicit-def dead \$sreg, implicit (?:killed )?\$sreg)");
  auto parsed = readBody(document);
  auto &function = parsed.function;
  std::map<std::string, int> pointers{{"$r25r24", 0}}, values;
  for (const auto &line : parsed.lines) {
    const auto [code, annotation] = instructionParts(line);
    std::smatch match;
    if (std::regex_match(code, match, Copy) && pointers.count(match[2].str())) {
      pointers[match[1].str()] = pointers.at(match[2].str());
      values.erase(match[1].str());
      continue;
    }
    if (std::regex_match(code, match, PointerOffset)) {
      pointers[match[1].str()] = getValue(pointers, match[2]) - integer(match[3]);
      values.erase(match[1].str());
      continue;
    }
    expect(std::regex_match(code, match, Opcode), "unsupported AVR word instruction: " + line);
    const std::string destination = match[1];
    Instruction operation(match[2]);
    const auto args = split(match[3].str(), ", ");
    const auto &op = operation.opcode;
    if (op == "COPY" && !destination.empty() && args.size() == 1) {
      values[destination] = getValue(values, args[0]);
      pointers.erase(destination);
      continue;
    }
    if (wordArithmetic(op) && destination == args[0] && args.size() >= 3) {
      operation.annotation = join(std::vector<std::string>(args.begin() + 2, args.end()));
      const bool readsCarry = op == "ADCWRdRr" || op == "SBCWRdRr";
      expect(readsCarry ? std::regex_match(operation.annotation, Carry)
                        : operation.annotation == "implicit-def $sreg", "unsupported word flag operands");
      operation.reads = {getValue(values, args[0]), getValue(values, args[1])};
    } else if (loadWord(op) || storeWord(op)) {
      const bool load = loadWord(op);
      const bool withOffset = op == "LDDWRdPtrQ" || op == "STDWPtrQRr";
      expect(load == !destination.empty() && args.size() == 1u + withOffset + !load,
             "unsupported AVR word address");
      operation.address = getValue(pointers, args[0]);
      if (withOffset)
        operation.immediate = integer(args[1]);
      if (!load)
        operation.reads = {getValue(values, args.back())};
      operation.annotation = annotation;
    } else {
      throw std::invalid_argument("unsupported AVR word opcode: " + line);
    }
    if (!destination.empty()) {
      const auto value = static_cast<int>(function.operations.size());
      operation.writes = {value};
      values[destination] = value;
      pointers.erase(destination);
    }
    function.operations.push_back(std::move(operation));
  }
  return std::move(function);
}

} // namespace

std::string allocateWords(std::string_view document) {
  const auto function = parseWords(document);
  const std::vector<int> pool{24, 18, 20, 22, 2, 4, 6, 8, 10, 12, 14, 16};
  auto live = plan(function.operations, pool.size());
  const auto exceptional = color(function, live, pool, 2);
  std::vector<std::tuple<int, int, std::string, int>> ranges;
  for (int value : live.valueOrder) {
    const auto &chain = live.chains.at(value);
    if (chain.size() > 1)
      ranges.emplace_back(live.segments[chain.front()].phases.back(),
                          live.segments[chain.back()].phases.front(), std::to_string(value), value);
  }
  // Number the homes by the first spill. Slot packing subsequently reuses
  // them between individual stores and the last load of that stored version.
  std::sort(ranges.begin(), ranges.end());
  std::vector<std::vector<std::string>> before(function.operations.size()), after(before.size());
  for (unsigned slot = 0; slot < ranges.size(); ++slot) {
    const auto &[end, last, spelling, value] = ranges[slot];
    const auto &chain = live.chains.at(value);
    (end % 2 ? after : before)[end / 2].push_back(spillStore(slot, regPair(live.home(end, value)), 2));
    for (auto it = chain.begin() + 1; it != chain.end(); ++it) {
      const auto &segment = live.segments[*it];
      before[segment.phases.front() / 2].push_back(spillLoad(slot, regPair(segment.home), 2));
    }
  }
  const int scratch = ranges.size();
  const int slots = scratch + std::any_of(exceptional.begin(), exceptional.end(), [](auto x) { return x != 0; });
  std::vector<std::string> code{regPair(26) + " = COPY $r25r24"};
  const auto z = regPair(30);
  std::optional<int> pointer;
  bool carry = false;
  for (unsigned i = 0; i < function.operations.size(); ++i) {
    code.insert(code.end(), before[i].begin(), before[i].end());
    const auto &op = function.operations[i];
    const auto dst = op.writes.empty() ? std::string() : regPair(live.home(2 * i + 1, op.writes[0]));
    std::vector<std::string> sources;
    for (int value : op.reads)
      sources.push_back(regPair(live.home(2 * i, value)));
    if (loadWord(op.opcode) || storeWord(op.opcode)) {
      if (pointer != op.address) {
        setPointer(code, 26, op.address, carry);
        pointer = op.address;
      }
      std::vector<std::string> args{z};
      if (op.immediate)
        args.push_back(std::to_string(*op.immediate));
      args.insert(args.end(), sources.begin(), sources.end());
      code.push_back((dst.empty() ? "" : "early-clobber " + dst + " = ") + op.opcode + ' ' +
                     join(args) + " :: " + op.annotation);
    } else {
      auto a = sources[0], b = sources[1];
      if (wordAdd(op.opcode) && dst == b)
        std::swap(a, b);
      if (exceptional[i]) {
        code.push_back(spillStore(scratch, a, 2));
        code.push_back(a + " = " + op.opcode + ' ' + a + ", " + b + ", " + op.annotation);
        code.push_back(dst + " = COPY " + a);
        code.push_back(spillLoad(scratch, a, 2));
      } else {
        if (dst != a)
          code.push_back(dst + " = COPY " + a);
        code.push_back(dst + " = " + op.opcode + ' ' + dst + ", " + b + ", " + op.annotation);
      }
      carry = op.opcode == "SUBWRdRr" || op.opcode == "ADDWRdRr";
    }
    code.insert(code.end(), after[i].begin(), after[i].end());
  }
  return writeBody(function, slots, 2, std::move(code));
}

} // namespace llvm::project_flow::avr
