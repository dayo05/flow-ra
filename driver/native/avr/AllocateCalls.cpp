#include "AVRMIR.h"
#include <algorithm>
#include <array>
#include <regex>
#include <set>
#include <stdexcept>

namespace llvm::project_flow::avr {
namespace {

constexpr std::array<int, 7> Preserved{2, 4, 6, 8, 10, 12, 14};
constexpr std::array<int, 5> Volatile{22, 24, 18, 20, 26};
constexpr std::array<int, 4> Arguments{22, 24, 18, 20};
constexpr std::array<int, 2> Results{22, 24};
constexpr int Base = 16;
constexpr int Z = 30;
const std::string Down = "ADJCALLSTACKDOWN 0, 0, implicit-def dead $sp, implicit-def dead $sreg, implicit $sp";

bool callFrameUp(const std::string &line) {
  return line == "ADJCALLSTACKUP 0, 0, implicit-def dead $r31r30, implicit $sp" ||
         line == "ADJCALLSTACKUP 0, 0, implicit-def dead $sp, implicit-def dead $sreg, implicit $sp";
}

std::string callLine(const std::string &target) {
  return "CALLk " + target + ", csr_normal, implicit $sp, implicit $r23r22, implicit $r25r24, "
         "implicit $r19r18, implicit $r21r20, implicit $r1, implicit-def $sp, "
         "implicit-def $r23r22, implicit-def $r25r24";
}

bool binaryWord(const std::string &name) { return wordAdd(name) || name == "SUBWRdRr"; }
bool unaryWord(const std::string &name) { return name == "LSLWRd" || name == "ASRWNRd"; }
bool loadByte(const std::string &name) { return name == "LDRdPtr" || name == "LDDRdPtrQ"; }
bool loadWord(const std::string &name) { return name == "LDWRdPtr" || name == "LDDWRdPtrQ"; }
bool storeWord(const std::string &name) { return name == "STWPtrRr" || name == "STDWPtrQRr"; }
bool wordClass(const std::string &regClass) { return regClass == "dregs" || regClass == "dregsnoz"; }

Function parseCalls(std::string_view document) {
  static const std::regex CopyPair(R"(^\$r\d+r\d+ = COPY )");
  static const std::regex Target(R"(^CALLk ([&@][A-Za-z_.$][\w.$]*),)");
  static const std::regex Killed(" killed ");
  static const std::regex ArgCopy(R"((\$r\d+r\d+) = COPY (%\d+))");
  static const std::regex ResultCopy(R"((%\d+):(?:dregs|dregsnoz) = COPY (?:killed )?(\$r\d+r\d+))");
  static const std::regex PtrCopy(R"((%\d+):(?:ptrregs|ptrdispregs|dldregs) = COPY (\S+))");
  static const std::regex PtrOffset(R"((%\d+):(?:dldregs|ptrregs|ptrdispregs) = (?:nuw )?SUBIWRdK (%\d+), (-?\d+), implicit-def dead \$sreg)");
  static const std::regex Opcode(R"((?:(?:early-clobber )?(%\d+):(dregs|dregsnoz|gpr8) = )?(?:(?:nsw|nuw) )*(\w+) (.*))");
  static const std::regex Decimal(R"(\d+)");
  static const std::regex RestrictedMemory(R"(volatile|atomic|addrspace|%stack|%fixed-stack)");
  auto parsed = readBody(document);
  auto &function = parsed.function;
  const auto &lines = parsed.lines;
  constexpr auto multiline = std::regex_constants::multiline;
  for (const std::string field : {"fixedStack", "callSites"})
    expect(std::regex_search(function.header, std::regex("^" + field + R"(:[ \t]*\[\]$)", multiline)),
           "unsupported call frame field " + field);
  for (const std::string field : {"isFrameAddressTaken", "isReturnAddressTaken", "hasOpaqueSPAdjustment",
                                 "hasStackMap", "hasPatchPoint", "hasVAStart", "hasTailCall"})
    expect(std::regex_search(function.header, std::regex("^  " + field + R"(:[ \t]*false$)", multiline)),
           "unsupported frame property " + field);
  expect(std::regex_search(function.header, std::regex(R"(^  stackProtector:[ \t]*''$)", multiline)),
         "unsupported stack protector");

  int created = 0;
  std::map<std::string, int> values, pointers{{"$r25r24", 0}};
  const auto fresh = [&](const std::string &destination) {
    expect(!destination.empty(), "missing AVR virtual destination");
    pointers.erase(destination);
    return values[destination] = ++created;
  };
  bool pending = false;
  for (unsigned i = 0; i < lines.size(); ++i) {
    const auto [code, annotation] = instructionParts(lines[i]);
    std::smatch match;
    if (code == Down) {
      expect(!pending && annotation.empty(), "unexpected AVR call-frame setup");
      pending = true;
      continue;
    }
    if (std::regex_search(code, CopyPair)) {
      expect(lines.size() - i >= 8, "incomplete AVR call sequence");
      expect(pending && std::regex_search(lines[i + 4], match, Target), "unsupported call target");
      Instruction call("call");
      call.annotation = callLine(match[1]);
      call.callFrame = lines[i + 5];
      expect(std::regex_replace(lines[i + 4], Killed, " ") == call.annotation && callFrameUp(call.callFrame),
             "unsupported AVR call signature or register mask");
      std::map<std::string, int> args, results;
      for (unsigned j = 0; j < 4; ++j) {
        expect(std::regex_match(lines[i + j], match, ArgCopy), "unsupported argument copy");
        args[match[1].str()] = getValue(values, match[2]);
      }
      for (unsigned j = 6; j < 8; ++j) {
        expect(std::regex_match(lines[i + j], match, ResultCopy), "unsupported return copy");
        results[match[2].str()] = fresh(match[1]);
      }
      for (int reg : Arguments)
        call.reads.push_back(getValue(args, regPair(reg)));
      for (int reg : Results)
        call.writes.push_back(getValue(results, regPair(reg)));
      function.operations.push_back(std::move(call));
      pointers.erase("$r25r24");
      i += 7;
      pending = false;
      continue;
    }
    if (std::regex_match(code, match, PtrCopy)) {
      expect(annotation.empty(), "annotated pointer copy");
      pointers[match[1].str()] = getValue(pointers, match[2]);
      values.erase(match[1].str());
      continue;
    }
    if (std::regex_match(code, match, PtrOffset)) {
      expect(annotation.empty(), "annotated pointer offset");
      pointers[match[1].str()] = getValue(pointers, match[2]) - integer(match[3]);
      values.erase(match[1].str());
      continue;
    }
    expect(std::regex_match(code, match, Opcode), "unsupported AVR call-body instruction: " + code);
    std::string destination = match[1];
    const std::string regClass = match[2];
    Instruction op(match[3]);
    const auto args = split(match[4].str(), ", ");
    const auto &name = op.opcode;
    if (name == "COPY") {
      expect(wordClass(regClass) && args.size() == 1 && annotation.empty(), "unsupported AVR word copy");
      values[destination] = getValue(values, args[0]);
      pointers.erase(destination);
      continue;
    }
    if (loadByte(name) || loadWord(name) || storeWord(name)) {
      const bool byte = loadByte(name);
      const bool load = byte || loadWord(name);
      const bool offset = name == "LDDWRdPtrQ" || name == "LDDRdPtrQ" || name == "STDWPtrQRr";
      expect(args.size() == 1u + offset + !load && (!offset || std::regex_match(args[1], Decimal)),
             "unsupported AVR call-body address");
      expect(load ? (byte ? regClass == "gpr8" : wordClass(regClass)) : destination.empty(),
             "unsupported call-body memory register class");
      const std::string prefix = std::string(load ? "(load (s" : "(store (s") + (byte ? "8) " : "16) ");
      expect(annotation.compare(0, prefix.size(), prefix) == 0 && annotation.back() == ')' &&
             !std::regex_search(annotation, RestrictedMemory), "unsupported data-space memory access");
      op.address = getValue(pointers, args[0]);
      if (offset)
        op.immediate = integer(args[1]);
      if (byte) {
        const std::regex extension(R"((%\d+):dregs = ZEXT )" + destination + R"(, implicit-def dead \$sreg)");
        expect(i + 1 < lines.size() && std::regex_match(lines[++i], match, extension),
               "unsupported byte-to-word extension");
        destination = match[1];
      }
      if (load)
        op.writes = {fresh(destination)};
      else
        op.reads = {getValue(values, args.back())};
      op.annotation = annotation;
    } else if (binaryWord(name) || unaryWord(name)) {
      const unsigned arity = binaryWord(name) ? 2 : 1;
      expect(wordClass(regClass) && args.size() > arity && args[0] == destination && annotation.empty(),
             "unsupported AVR arithmetic operand");
      for (unsigned j = 0; j < arity; ++j)
        op.reads.push_back(getValue(values, args[j]));
      op.annotation = join(std::vector<std::string>(args.begin() + arity, args.end()));
      std::string flagPattern = R"(implicit-def (?:dead )?\$sreg)";
      if (name == "ADCWRdRr")
        flagPattern += R"(, implicit (?:killed )?\$sreg)";
      if (name == "ASRWNRd")
        flagPattern = "(?:[1-9]|1[0-5]), " + flagPattern;
      expect(std::regex_match(op.annotation, std::regex(flagPattern)), "unsupported AVR flag or shift operand");
      op.writes = {fresh(destination)};
    } else {
      throw std::invalid_argument("unsupported AVR call-body opcode: " + name);
    }
    function.operations.push_back(std::move(op));
  }
  expect(!pending, "unclosed AVR call frame");
  return std::move(function);
}

void parallelMoves(std::vector<std::string> &code, std::vector<std::pair<int, int>> moves) {
  moves.erase(std::remove_if(moves.begin(), moves.end(), [](const auto &move) {
    return move.first == move.second;
  }), moves.end());
  while (!moves.empty()) {
    const auto ready = std::find_if(moves.begin(), moves.end(), [&](const auto &move) {
      return std::none_of(moves.begin(), moves.end(), [&](const auto &other) {
        return other.second == move.first;
      });
    });
    if (ready != moves.end()) {
      code.push_back(regPair(ready->first) + " = COPY " + regPair(ready->second));
      moves.erase(ready);
      continue;
    }
    const int saved = moves.front().first;
    code.push_back(regPair(Z) + " = COPY " + regPair(saved));
    for (auto &move : moves)
      if (move.second == saved)
        move.second = Z;
  }
}

} // namespace

std::string allocateCalls(std::string_view document) {
  const auto function = parseCalls(document);
  std::vector<int> pool(Volatile.begin(), Volatile.end());
  pool.insert(pool.end(), Preserved.begin(), Preserved.end());
  const auto live = plan(function.operations, pool.size(), Volatile.size());
  std::map<int, int> slots;
  for (int value : live.valueOrder)
    if (live.chains.at(value).size() > 1) {
      const int index = slots.size();
      slots.emplace(value, index);
    }
  std::vector<std::string> code{regPair(Base) + " = COPY $r25r24"};
  std::vector<std::pair<int, int>> homes;
  std::optional<int> pointer;
  bool carry = false;
  const auto find = [&](int value) {
    return std::find_if(homes.begin(), homes.end(), [=](const auto &entry) { return entry.first == value; });
  };
  const auto available = [&](int reg) {
    return std::none_of(homes.begin(), homes.end(), [=](const auto &entry) { return entry.second == reg; });
  };
  const auto take = [&](int value, const std::vector<int> &preferred = {}) {
    const auto first = std::find_if(preferred.begin(), preferred.end(), available);
    int reg;
    if (first != preferred.end()) {
      reg = *first;
    } else {
      const auto fallback = std::find_if(pool.begin(), pool.end(), available);
      expect(fallback != pool.end(), "no free AVR pair at this access");
      reg = *fallback;
    }
    homes.emplace_back(value, reg);
    return reg;
  };
  const auto expire = [&](int phase, const std::vector<int> &seen) {
    for (int value : seen) {
      const auto index = live.index(phase, value);
      const auto &segment = live.segments[index];
      const auto home = find(value);
      if (segment.phases.back() != phase || home == homes.end())
        continue;
      if (slots.count(value) && live.chains.at(value).front() == index)
        code.push_back(spillStore(slots.at(value), regPair(home->second), 2));
      homes.erase(home);
    }
  };

  for (unsigned i = 0; i < function.operations.size(); ++i) {
    const auto &op = function.operations[i];
    const auto &name = op.opcode;
    std::vector<int> sources;
    for (int value : op.reads) {
      const auto &segment = live.segments[live.index(2 * i, value)];
      if (segment.phases.front() == static_cast<int>(2 * i) && find(value) == homes.end())
        code.push_back(spillLoad(slots.at(value), regPair(take(value)), 2));
      const auto home = find(value);
      if (home == homes.end())
        throw std::logic_error("missing AVR call operand home");
      sources.push_back(home->second);
    }
    expire(2 * i, op.reads);
    if (name == "call") {
      std::vector<int> saved;
      for (int reg : Preserved)
        if (available(reg))
          saved.push_back(reg);
      std::vector<std::pair<int, int>> moves;
      for (unsigned j = 0; j < Arguments.size(); ++j)
        moves.emplace_back(Arguments[j], sources[j]);
      auto next = saved.begin();
      for (auto &[value, home] : homes) {
        if (std::find(Volatile.begin(), Volatile.end(), home) == Volatile.end())
          continue;
        expect(next != saved.end(), "not enough preserved AVR pairs at call");
        moves.emplace_back(*next, home);
        home = *next++;
      }
      code.push_back(Down);
      parallelMoves(code, std::move(moves));
      code.push_back(op.annotation);
      code.push_back(op.callFrame);
      for (unsigned j = 0; j < Results.size(); ++j)
        homes.emplace_back(op.writes[j], Results[j]);
      pointer.reset();
      carry = false;
    } else if (loadByte(name) || loadWord(name) || storeWord(name)) {
      if (pointer != op.address) {
        setPointer(code, Base, op.address, carry);
        pointer = op.address;
      }
      auto address = regPair(Z);
      if (op.immediate)
        address += ", " + std::to_string(*op.immediate);
      if (storeWord(name)) {
        code.push_back(name + ' ' + address + ", " + regPair(sources[0]) + " :: " + op.annotation);
      } else {
        const int dst = take(op.writes[0]);
        if (loadByte(name)) {
          code.push_back(regByte(dst) + " = " + name + ' ' + address + " :: " + op.annotation);
          code.push_back(regPair(dst) + " = ZEXT " + regByte(dst) + ", implicit-def dead $sreg");
          carry = false;
        } else {
          code.push_back("early-clobber " + regPair(dst) + " = " + name + ' ' + address + " :: " + op.annotation);
        }
      }
    } else {
      int left = sources.front();
      std::vector<int> tail(sources.begin() + 1, sources.end());
      const int dst = take(op.writes[0], wordAdd(name) ? sources : std::vector<int>{left});
      if (wordAdd(name) && !tail.empty() && dst == tail[0])
        std::swap(left, tail[0]);
      if (dst != left) {
        if (std::find(tail.begin(), tail.end(), dst) != tail.end()) {
          code.push_back(regPair(Z) + " = COPY " + regPair(dst));
          std::replace(tail.begin(), tail.end(), dst, Z);
          pointer.reset();
        }
        code.push_back(regPair(dst) + " = COPY " + regPair(left));
      }
      std::vector<std::string> args{regPair(dst)};
      for (int reg : tail)
        args.push_back(regPair(reg));
      args.push_back(op.annotation);
      code.push_back(regPair(dst) + " = " + name + ' ' + join(args));
      carry = op.annotation.find("implicit-def $sreg") != std::string::npos;
    }
    expire(2 * i + 1, op.writes);
  }
  if (!homes.empty())
    throw std::logic_error("residency remains live after AVR return");
  return writeBody(function, slots.size(), 2, std::move(code));
}

} // namespace llvm::project_flow::avr
