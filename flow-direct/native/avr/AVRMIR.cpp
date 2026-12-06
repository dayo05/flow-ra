#include "AVRMIR.h"
#include "AVRFlow.h"
#include <algorithm>
#include <charconv>
#include <numeric>
#include <regex>
#include <set>
#include <stdexcept>
#include <tuple>

namespace llvm::project_flow::avr {
namespace {

constexpr auto Multiline = std::regex_constants::multiline;
const std::regex HeaderEnd(R"(^body:[ \t]*\|\n)", Multiline);
const std::regex EmptyStack(R"(^stack:[ \t]*\[\]$)", Multiline);
const std::regex Label(R"(bb\.\d+(?: \([^()]*\))?:)");
const std::regex MachineDocument(R"(^---[ \t]*\n(?=name:))", Multiline);
const std::regex NonemptyFixedStack(R"(^fixedStack:[ \t]*\[\]$)", Multiline);
const std::regex UnsuitableFrame(
    R"(^  (?:isFrameAddressTaken|isReturnAddressTaken|hasStackMap|hasPatchPoint|hasOpaqueSPAdjustment|hasVAStart|hasTailCall):[ \t]*true$)",
    Multiline);
const std::regex UnsuitableBody(R"(\b(?:volatile|atomic|INLINEASM|CFI_INSTRUCTION)\b)");
const std::regex Calls(R"(\bCALLk\b)");
const std::regex Words(R"(\b(?:ADDWRdRr|SUBWRdRr|ADCWRdRr|SBCWRdRr)\b)");

} // namespace

void expect(bool condition, const std::string &reason) {
  if (!condition)
    throw std::invalid_argument(reason);
}

std::string trim(std::string_view text) {
  const auto begin = text.find_first_not_of(" \t\r\n");
  if (begin == std::string_view::npos)
    return {};
  return std::string(text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1));
}

std::vector<std::string> split(std::string_view text, std::string_view separator) {
  std::vector<std::string> parts;
  for (;;) {
    const auto end = text.find(separator);
    parts.emplace_back(text.substr(0, end));
    if (end == std::string_view::npos)
      return parts;
    text.remove_prefix(end + separator.size());
  }
}

std::string join(const std::vector<std::string> &parts, std::string_view separator) {
  std::string text;
  for (unsigned i = 0; i < parts.size(); ++i) {
    if (i)
      text += separator;
    text += parts[i];
  }
  return text;
}

std::pair<std::string, std::string> instructionParts(const std::string &line) {
  const auto delimiter = line.find(" :: ");
  return {line.substr(0, delimiter), delimiter == std::string::npos ? "" : line.substr(delimiter + 4)};
}

int getValue(const std::map<std::string, int> &table, const std::string &name) {
  const auto found = table.find(name);
  expect(found != table.end(), "unsupported or undefined AVR operand " + name);
  return found->second;
}

int integer(const std::string &text) {
  int result = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
  expect(parsed.ec == std::errc() && parsed.ptr == text.data() + text.size(),
         "invalid AVR MIR integer " + text);
  return result;
}

Body readBody(std::string_view document, bool onlyFirstBlock) {
  const std::string text(document);
  std::smatch body;
  expect(std::regex_search(text, body, HeaderEnd), "missing AVR MIR body");
  Body result;
  result.function.header = text.substr(0, body.position());
  expect(std::regex_search(result.function.header, EmptyStack), "existing AVR stack frame");
  auto lines = split(body.suffix().str(), "\n");
  for (auto &line : lines)
    line = trim(line);
  lines.erase(std::remove_if(lines.begin(), lines.end(), [](const auto &line) {
    return line.empty() || line == "...";
  }), lines.end());
  expect(lines.size() >= 3 && std::regex_match(lines.front(), Label) &&
         (!onlyFirstBlock || lines.front().compare(0, 4, "bb.0") == 0) &&
         lines[1] == "liveins: $r25r24" && lines.back() == "RET implicit $r1",
         "expected a straight-line AVR function taking one pointer and returning void");
  result.function.label = lines.front();
  result.lines.assign(lines.begin() + 2, lines.end() - 1);
  return result;
}

std::string writeBody(const Function &function, int spillSlots, int slotBytes,
                      std::vector<std::string> code) {
  static const std::regex VirtualRegisters(R"(^registers:[\s\S]*?^liveins:)", Multiline);
  static const std::regex VirtualLivein(R"(virtual-reg: '%\d+')");
  static const std::regex Properties(R"(^(noVRegs|tracksDebugUserValues):[ \t]*false$)", Multiline);
  static const std::regex Alignment(R"(^  maxAlignment:[ \t]*\d+$)", Multiline);
  auto header = std::regex_replace(function.header, VirtualRegisters, "registers:       []\nliveins:");
  header = std::regex_replace(header, VirtualLivein, "virtual-reg: ''");
  header = std::regex_replace(header, Properties, "$1: true");
  if (spillSlots) {
    std::string frame = "stack:";
    for (int i = 0; i < spillSlots; ++i)
      frame += "\n  - { id: " + std::to_string(i) + ", type: spill-slot, size: " +
               std::to_string(slotBytes) + ", alignment: 1 }";
    // The synthesized frame marker lets AVR frame-index lowering use Y.
    frame += "\n  - { id: " + std::to_string(spillSlots) + ", type: variable-sized, alignment: 1 }";
    header = std::regex_replace(header, EmptyStack, frame);
    header = std::regex_replace(header, Alignment, "  maxAlignment:    1");
  }
  auto text = header + "body:             |\n  " + function.label + "\n    liveins: $r25r24\n\n";
  for (auto &line : code)
    text += "    " + line + '\n';
  return text + "    RET implicit $r1\n\n...\n";
}

Residency plan(const std::vector<Instruction> &operations, int homes, int clobbers) {
  std::set<std::pair<std::string, int>> names;
  int nextClobber = -1;
  std::vector<std::vector<int>> writes;
  for (unsigned i = 0; i < operations.size(); ++i) {
    const auto &op = operations[i];
    writes.push_back(op.writes);
    for (int value : op.writes)
      names.emplace(std::to_string(value), value);
    if (op.opcode == "call")
      for (int j = 0; j < clobbers - static_cast<int>(op.writes.size()); ++j) {
        names.emplace("clobber" + std::to_string(i) + '_' + std::to_string(j), nextClobber);
        writes.back().push_back(nextClobber--);
      }
  }
  std::map<int, int> ids;
  std::vector<int> values;
  for (const auto &[name, value] : names) {
    ids[value] = values.size();
    values.push_back(value);
  }
  std::vector<TrafficAccess> accesses;
  std::vector<int> offsets{0};
  unsigned reads = 0;
  for (unsigned i = 0; i < operations.size(); ++i) {
    const auto append = [&](const auto &set, int cost) {
      std::set<int> seen;
      for (int value : set)
        if (seen.insert(value).second)
          accesses.push_back({ids.at(value), cost});
      offsets.push_back(accesses.size());
      return seen.size();
    };
    reads += append(operations[i].reads, 1);
    append(writes[i], 0);
  }
  std::vector<RetainedAccess> intervals(reads);
  TrafficResult statistics{};
  const int result = flow_avr_plan(offsets.size() - 1, offsets.data(), accesses.data(), values.size(),
                                   homes, 512, intervals.data(), &statistics);
  if (result == -2)
    throw std::invalid_argument("AVR operation exceeds the residency model");
  if (result < 0)
    throw std::runtime_error("AVR traffic search failed");
  std::set<std::tuple<int, int, int>> kept;
  for (int i = 0; i < result; ++i) {
    const auto &interval = intervals[i];
    if (interval.retained)
      kept.emplace(values[interval.value], interval.previousInstruction, interval.instruction);
  }
  Residency model;
  for (unsigned i = 0; i < operations.size(); ++i) {
    const auto add = [&](int value, int phase, bool define) {
      if (model.binding.count({phase, value}))
        return;
      auto &chain = model.chains[value];
      if (define)
        model.valueOrder.push_back(value);
      if (define || !kept.count({value, model.segments[chain.back()].phases.back() / 2, phase / 2})) {
        chain.push_back(model.segments.size());
        model.segments.push_back({value, {}});
      }
      model.segments[chain.back()].phases.push_back(phase);
      model.binding.emplace(std::make_pair(phase, value), chain.back());
    };
    for (int value : operations[i].reads)
      add(value, 2 * i, false);
    for (int value : operations[i].writes)
      add(value, 2 * i + 1, true);
  }
  return model;
}

std::vector<unsigned char> color(const Function &function, Residency &live,
                                 const std::vector<int> &pool, int bytes) {
  std::vector<int> order(live.segments.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(), [&](int a, int b) {
    const auto &lhs = live.segments[a];
    const auto &rhs = live.segments[b];
    return std::tie(lhs.phases.front(), lhs.value) < std::tie(rhs.phases.front(), rhs.value);
  });
  std::vector<int> index(order.size());
  for (unsigned i = 0; i < order.size(); ++i)
    index[order[i]] = i;
  const auto all = (std::uint32_t(1) << pool.size()) - 1;
  std::uint32_t upper = 0;
  for (unsigned i = 0; i < pool.size(); ++i)
    if (pool[i] >= 16)
      upper |= std::uint32_t(1) << i;
  std::vector<AVRSegment> segments;
  std::vector<int> preferences;
  for (int id : order) {
    const auto &segment = live.segments[id];
    const int phase = segment.phases.front();
    const auto &op = function.operations[phase / 2];
    AVRSegment request{phase, segment.phases.back(), all, static_cast<int>(preferences.size()), 0, -1, bytes == 2};
    if (phase % 2 && bytes == 1) {
      if (byteImmediate(op.opcode))
        request.legalHomes = upper;
      if (byteImmediate(op.opcode) || byteCommutative(op.opcode) || op.opcode == "COPY")
        for (int value : op.reads)
          preferences.push_back(index[live.index(phase - 1, value)]);
    }
    if (phase % 2 && bytes == 2 && wordArithmetic(op.opcode)) {
      preferences.push_back(index[live.index(phase - 1, op.reads[0])]);
      const int rhs = index[live.index(phase - 1, op.reads[1])];
      if (wordAdd(op.opcode))
        preferences.push_back(rhs);
      else
        request.avoid = rhs;
    }
    request.preferenceCount = preferences.size() - request.preferenceOffset;
    segments.push_back(request);
  }
  std::vector<int> registers(order.size());
  std::vector<unsigned char> exceptional(order.size()), fixup(function.operations.size());
  const auto status = flow_avr_color(order.size(), segments.data(), preferences.data(),
                                     registers.data(), exceptional.data());
  if (status < 0)
    throw std::runtime_error("AVR physical allocation failed");
  expect(status == 1, "no legal AVR home for the residency plan");
  for (unsigned i = 0; i < order.size(); ++i) {
    live.segments[order[i]].home = pool[registers[i]];
    fixup[segments[i].firstPhase / 2] |= exceptional[i];
  }
  return fixup;
}

bool wordAdd(const std::string &op) { return op == "ADDWRdRr" || op == "ADCWRdRr"; }
bool wordArithmetic(const std::string &op) { return wordAdd(op) || op == "SUBWRdRr" || op == "SBCWRdRr"; }
bool byteImmediate(const std::string &op) { return op == "ASRBNRd" || op == "ANDIRdK"; }
bool byteCommutative(const std::string &op) { return op == "EORRdRr" || op == "ADDRdRr"; }
std::string regByte(int number) { return "$r" + std::to_string(number); }
std::string regPair(int low) { return regByte(low + 1) + 'r' + std::to_string(low); }

std::string spillStore(int slot, const std::string &reg, int bytes) {
  const auto home = "%stack." + std::to_string(slot);
  return bytes == 1 ? "STDPtrQRr " + home + ", 0, " + reg + " :: (store (s8) into " + home + ')' :
      "STDWPtrQRr " + home + ", 0, " + reg + " :: (store (s16) into " + home + ", align 1)";
}

std::string spillLoad(int slot, const std::string &reg, int bytes) {
  const auto home = "%stack." + std::to_string(slot);
  return bytes == 1 ? reg + " = LDDRdPtrQ " + home + ", 0 :: (load (s8) from " + home + ')' :
      "early-clobber " + reg + " = LDDWRdPtrQ " + home + ", 0 :: (load (s16) from " + home + ", align 1)";
}

void setPointer(std::vector<std::string> &code, int base, int offset, bool carry) {
  const auto z = regPair(30);
  code.push_back(z + " = COPY " + regPair(base));
  if (!offset)
    return;
  if (carry)
    code.emplace_back("$r0 = INRdA 63");
  code.push_back(z + " = SUBIWRdK " + z + ", " + std::to_string(-static_cast<long long>(offset)) +
                 ", implicit-def dead $sreg");
  if (carry)
    code.emplace_back("OUTARr 63, $r0");
}

std::optional<std::string> allocateSingle(std::string_view document) {
  const std::string text(document);
  const auto body = text.substr(text.find("body:"));
  try {
    expect(text.find("body:") != std::string::npos &&
           !std::regex_search(text, UnsuitableFrame) &&
           std::regex_search(text, NonemptyFixedStack) &&
           !std::regex_search(body, UnsuitableBody), "unsupported AVR frame or operand");
    if (std::regex_search(body, Calls))
      return packSlots(allocateCalls(text));
    if (std::regex_search(body, Words))
      return packSlots(allocateWords(text));
    return packSlots(allocateBytes(text));
  } catch (const std::invalid_argument &) {
    return std::nullopt;
  }
}

std::optional<std::string> allocateMIR(std::string_view module) {
  const std::string input(module);
  auto first = std::sregex_iterator(input.begin(), input.end(), MachineDocument);
  const auto end = std::sregex_iterator();
  if (first == end)
    return std::nullopt;
  std::string output = input.substr(0, first->position());
  std::vector<std::string> rejected;
  // Straight-line functions are planned one by one. A function outside the
  // model is emitted unchanged so the ordinary pass still allocates it.
  while (first != end) {
    const auto start = first->position() + first->length();
    ++first;
    const auto stop = first == end ? input.size() : first->position();
    const auto document = input.substr(start, stop - start);
    output += "---\n";
    try {
      const auto body = document.substr(document.find("body:"));
      expect(!std::regex_search(document, UnsuitableFrame) &&
             std::regex_search(document, NonemptyFixedStack) &&
             !std::regex_search(body, UnsuitableBody), "unsupported AVR frame or operand");
      if (std::regex_search(body, Calls))
        output += packSlots(allocateCalls(document));
      else if (std::regex_search(body, Words))
        output += packSlots(allocateWords(document));
      else
        output += packSlots(allocateBytes(document));
    } catch (const std::invalid_argument &) {
      // A rejected function keeps virtual registers, so it cannot share a MIR
      // round trip with planned functions. Report it for a separate compile.
      static const std::regex Name(R"(^name:[ \t]*(\S+))", Multiline);
      std::smatch match;
      const std::string head = document.substr(0, document.find("body:"));
      if (std::regex_search(head, match, Name))
        rejected.push_back(match[1].str());
      output += "---\n" + document;
    }
  }
  if (!rejected.empty()) {
    std::string why = "unplanned functions keep virtual registers:";
    for (const auto &name : rejected)
      why += ' ' + name;
    throw std::invalid_argument(why);
  }
  return output;
}

} // namespace llvm::project_flow::avr
