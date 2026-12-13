#ifndef PROJECT_FLOW_AVR_MIR_H
#define PROJECT_FLOW_AVR_MIR_H

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace llvm::project_flow::avr {

// A syntactically valid form outside the straight-line allocator's scope
// is passed to the ordinary AVR Flow allocator for the entire module.
std::optional<std::string> allocateMIR(std::string_view module);

struct Instruction {
  std::string opcode;
  std::vector<int> reads;
  std::vector<int> writes;
  std::optional<int> immediate;
  int address = 0;
  std::string annotation;
  std::string callFrame;

  explicit Instruction(std::string opcode) : opcode(std::move(opcode)) {}
};

struct Function {
  std::string header;
  std::string label;
  std::vector<Instruction> operations;
};

struct Body {
  Function function;
  std::vector<std::string> lines;
};

struct Segment {
  int value;
  std::vector<int> phases;
  int home = -1;
};

struct Residency {
  std::vector<int> valueOrder;
  std::map<int, std::vector<int>> chains;
  std::map<std::pair<int, int>, int> binding;
  std::vector<Segment> segments;

  int index(int phase, int value) const { return binding.at({phase, value}); }
  int home(int phase, int value) const { return segments[index(phase, value)].home; }
};

void expect(bool condition, const std::string &reason);
std::string trim(std::string_view text);
std::vector<std::string> split(std::string_view text, std::string_view separator);
std::string join(const std::vector<std::string> &parts, std::string_view separator = ", ");
std::pair<std::string, std::string> instructionParts(const std::string &line);
int getValue(const std::map<std::string, int> &table, const std::string &name);
int integer(const std::string &text);
Body readBody(std::string_view document, bool onlyFirstBlock = true);
std::string writeBody(const Function &function, int spillSlots, int slotBytes,
                      std::vector<std::string> code);
std::string packSlots(std::string document);
Residency plan(const std::vector<Instruction> &operations, int homes, int clobbers = 0);

// Plan one machine function and return its MIR document, or nullopt when the
// function is outside the straight-line model.
std::optional<std::string> allocateSingle(std::string_view document);
std::vector<unsigned char> color(const Function &function, Residency &live,
                                 const std::vector<int> &pool, int bytes);
bool wordAdd(const std::string &opcode);
bool wordArithmetic(const std::string &opcode);
bool byteImmediate(const std::string &opcode);
bool byteCommutative(const std::string &opcode);
std::string regByte(int number);
std::string regPair(int low);
std::string spillStore(int slot, const std::string &reg, int bytes);
std::string spillLoad(int slot, const std::string &reg, int bytes);
void setPointer(std::vector<std::string> &code, int base, int offset, bool carry);
std::string allocateBytes(std::string_view document);
std::string allocateWords(std::string_view document);
std::string allocateCalls(std::string_view document);

} // namespace llvm::project_flow::avr

#endif
