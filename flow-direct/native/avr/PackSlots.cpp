#include "AVRMIR.h"
#include <algorithm>
#include <functional>
#include <limits>
#include <queue>
#include <regex>
#include <stdexcept>

namespace llvm::project_flow::avr {
namespace {

std::string frameRow(int index, int bytes) {
  return "  - { id: " + std::to_string(index) + ", type: spill-slot, size: " +
         std::to_string(bytes) + ", alignment: 1 }\n";
}

std::string frameMarker(int index) {
  return "  - { id: " + std::to_string(index) + ", type: variable-sized, alignment: 1 }\n";
}

std::string frameRows(int slots, int bytes) {
  std::string rows;
  for (int index = 0; index < slots; ++index)
    rows += frameRow(index, bytes);
  return rows + frameMarker(slots);
}

} // namespace

std::string packSlots(std::string document) {
  static const std::regex Frame(R"(^stack:[ \t]*(?:\[\])?\n((?:  [^\n]*\n)*))",
                                std::regex_constants::multiline);
  static const std::regex Slot(R"(%stack\.(\d+)\b)");
  static const std::regex ByteStore(R"(STDPtrQRr %stack\.(\d+), 0, \$r\d+ :: \(store \(s8\) into %stack\.\1\))");
  static const std::regex ByteLoad(R"(\$r\d+ = LDDRdPtrQ %stack\.(\d+), 0 :: \(load \(s8\) from %stack\.\1\))");
  static const std::regex WordStore(R"(STDWPtrQRr %stack\.(\d+), 0, \$r\d+r\d+ :: \(store \(s16\) into %stack\.\1, align 1\))");
  static const std::regex WordLoad(R"(early-clobber \$r\d+r\d+ = LDDWRdPtrQ %stack\.(\d+), 0 :: \(load \(s16\) from %stack\.\1, align 1\))");
  const auto body = document.find("body:");
  expect(body != std::string::npos, "missing AVR MIR stack body");
  auto header = document.substr(0, body);
  const auto content = document.substr(body + 5);
  std::smatch frame;
  expect(std::regex_search(header, frame, Frame) && !std::regex_search(header, Slot),
         "unsupported AVR spill frame description");
  const auto rows = frame[1].str();
  if (rows.empty() && !std::regex_search(content, Slot))
    return document;
  const int slots = std::count(rows.begin(), rows.end(), '\n') - 1;
  expect(slots >= 0, "missing AVR frame marker");
  const int bytes = rows == frameRows(slots, 1) ? 1 : 2;
  expect(rows == frameRows(slots, bytes), "unsupported AVR spill slots");
  const auto &storePattern = bytes == 1 ? ByteStore : WordStore;
  const auto &loadPattern = bytes == 1 ? ByteLoad : WordLoad;

  constexpr unsigned missing = std::numeric_limits<unsigned>::max();
  auto lines = split(content, "\n");
  std::vector<unsigned> current(slots, missing), accesses(lines.size(), missing);
  std::vector<std::pair<unsigned, unsigned>> intervals;
  for (unsigned position = 0; position < lines.size(); ++position) {
    if (lines[position].find("%stack.") == std::string::npos)
      continue;
    const auto instruction = trim(lines[position]);
    std::smatch match;
    const bool store = std::regex_match(instruction, match, storePattern);
    expect(store || std::regex_match(instruction, match, loadPattern),
           "unsupported spill instruction: " + instruction);
    const int home = integer(match[1]);
    expect(home >= 0 && home < slots, "undeclared AVR spill slot");
    if (store) {
      current[home] = intervals.size();
      intervals.emplace_back(position, position);
    } else {
      expect(current[home] != missing, "reload precedes the first store");
      intervals[current[home]].second = position;
    }
    accesses[position] = current[home];
  }
  expect(std::none_of(current.begin(), current.end(), [](unsigned index) { return index == missing; }) &&
         std::none_of(intervals.begin(), intervals.end(), [](const auto &range) { return range.first == range.second; }),
         "each AVR spill version must be reloaded");

  using Expiration = std::pair<unsigned, int>;
  std::priority_queue<Expiration, std::vector<Expiration>, std::greater<Expiration>> active;
  std::priority_queue<int, std::vector<int>, std::greater<int>> free;
  std::vector<int> homes;
  int count = 0;
  for (const auto &[first, last] : intervals) {
    while (!active.empty() && active.top().first < first) {
      free.push(active.top().second);
      active.pop();
    }
    int home;
    if (free.empty()) {
      home = count++;
    } else {
      home = free.top();
      free.pop();
    }
    homes.push_back(home);
    active.emplace(last, home);
  }
  if (count == slots)
    return document;
  header.replace(frame.position(), frame.length(), "stack:\n" + frameRows(count, bytes));
  for (unsigned position = 0; position < lines.size(); ++position)
    if (accesses[position] != missing)
      lines[position] = std::regex_replace(lines[position], Slot,
                                           "%stack." + std::to_string(homes[accesses[position]]));
  return header + "body:" + join(lines, "\n");
}

} // namespace llvm::project_flow::avr
