#include "ThumbPlacement.h"
#include "ThumbAllocationCost.h"
#include "ToolProcess.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"
#include <array>
#include <cmath>
#include <map>
#include <stdexcept>
#include <vector>

namespace llvm::project_flow {
namespace {

namespace fs = std::filesystem;
using Costs = std::map<std::string, ThumbAllocationCost>;
using Choices = std::map<std::string, unsigned>;

enum Lifetime : unsigned {
  Late = 1 << 0,
  Density = 1 << 1,
  Ordered = 1 << 2,
  LongGroup = 1 << 3,
  Versions = 1 << 4,
  // Reserving a second home for the loop gap plan costs one register per
  // loop; it pays off on cyclic pressure (ud) and costs on long straight
  // bodies, so it is chosen per function like the other lifetime trials.
  Reserve = 1 << 5
};

enum Physical : unsigned {
  Unrestricted = 1 << 0,
  Classic = 1 << 1
};

constexpr std::array<unsigned, 14> LifetimeTrials{
    0, Late, Density, Density | Ordered, Late | Density, Late | Density | Ordered,
    LongGroup, Late | LongGroup, Versions, Late | Versions, Density | Versions,
    Late | Density | Versions, Reserve, Late | Density | Versions | Reserve};
constexpr std::array<unsigned, 3> PhysicalTrials{0, Unrestricted, Classic};

// These are shared by the lifetime trials and final compilation. Frame-address
// sharing belongs to the physical trials because their placements can differ.
constexpr std::array Policy{
    "-flow-ra-loop-residency", "-flow-ra-local-order", "-flow-ra-target-priority",
    "-flow-ra-evict-retry", "-flow-ra-copy-cost", "-flow-ra-repair",
    "-flow-ra-loop-defer-all-hot-spills", "-flow-ra-thumb16",
    "-flow-ra-loop-group-distance=16", "-flow-ra-loop-address-remat",
    "-flow-ra-loop-retain-reloads", "-flow-ra-forward-spill-stores",
    "-flow-ra-restore-stable-spill-sources", "-flow-ra-hoist-loop-recoveries",
    "-flow-ra-loop-literal-remat", "-flow-ra-retain-spill-reloads",
    "-flow-ra-forward-tied-spills", "-flow-ra-drop-overwritten-spills",
    "-flow-ra-weight-thumb-encodings", "-flow-ra-cache-mutable-loop-spills",
    "-flow-ra-forward-spill-aliases", "-flow-ra-write-back-loop-spills",
    "-flow-ra-replan-spill-windows", "-flow-ra-defer-spill-replan",
    "-flow-ra-replan-spill-regions", "-flow-ra-replan-cfg-spill-windows",
    "-flow-ra-compare-replanned-eviction", "-flow-ra-keep-version-remainder",
    "-flow-ra-propagate-loop-entry-copies", "-flow-ra-price-thumb-immediates",
    "-flow-ra-thumb-immediate-loop-depth=2", "-flow-ra-price-thumb-address-windows"};

struct Setting {
  unsigned bit;
  StringRef option;
};

constexpr Setting LifetimeSettings[]{
    {Late, "loop-residency-disabled-functions"}, {Density, "spill-density-functions"},
    {Ordered, "spill-traffic-functions"}, {LongGroup, "alternate-loop-group-functions"},
    {Versions, "block-version-functions"},
    {Reserve, "loop-capacity-reserve-functions"}};
constexpr Setting PhysicalSettings[]{
    {Unrestricted, "thumb-immediate-unrestricted-functions"},
    {Classic, "thumb-immediate-disabled-functions"}};

template <class T> T checked(Expected<T> result) {
  if (!result)
    throw std::runtime_error(toString(result.takeError()));
  return std::move(*result);
}

double counter(const json::Object &row, StringRef field) {
  const auto value = row.getNumber(field);
  if (!value || !std::isfinite(*value) || *value < 0)
    throw std::runtime_error("missing Thumb allocation counter " + field.str());
  return *value;
}

Costs loadCosts(const fs::path &object, const fs::path &report) {
  const auto binary = checked(object::createBinary(object.string()));
  const auto *elf = dyn_cast<object::ELFObjectFileBase>(binary.getBinary());
  if (!elf)
    throw std::runtime_error("expected a Thumb ELF object");
  std::map<std::string, uint64_t> sizes;
  for (const auto &symbol : elf->symbols()) {
    const auto size = object::ELFSymbolRef(symbol).getSize();
    if (size && checked(symbol.getType()) == object::SymbolRef::ST_Function)
      sizes[checked(symbol.getName()).str()] = size;
  }
  Costs costs;
  if (!fs::exists(report))
    return costs;
  const auto content = readFile(report);
  StringRef lines(content);
  while (!lines.empty()) {
    const auto [line, remaining] = lines.split('\n');
    lines = remaining;
    const auto entry = checked(json::parse(line));
    const auto *row = entry.getAsObject();
    if (!row || !row->getString("name"))
      throw std::runtime_error("invalid Thumb allocation report");
    const auto name = row->getString("name")->str();
    const auto size = sizes.find(name);
    if (size == sizes.end())
      continue;
    // Preserve the addition order used by the measured policy.
    const double weighted = counter(*row, "weighted_instructions") +
                            2 * counter(*row, "weighted_spill_reloads") +
                            counter(*row, "weighted_spill_stores");
    ThumbAllocationCost cost{weighted, counter(*row, "estimated_instructions"),
        counter(*row, "spill_stores"), counter(*row, "reloads"),
        counter(*row, "replanned_version_groups"), static_cast<double>(size->second)};
    if (!costs.emplace(name, cost).second)
      throw std::runtime_error("duplicate Thumb allocation report for " + name);
  }
  return costs;
}

void addChoices(std::vector<std::string> &command, const fs::path &scratch,
                const Choices &choices, ArrayRef<Setting> settings) {
  for (const auto &setting : settings) {
    json::Array functions;
    for (const auto &[name, mode] : choices)
      if (mode & setting.bit)
        functions.emplace_back(name);
    if (functions.empty())
      continue;
    const auto path = scratch / (setting.option.str() + ".json");
    std::string text;
    raw_string_ostream stream(text);
    stream << json::Value(std::move(functions));
    writeFile(path, text);
    command.push_back("-flow-ra-" + setting.option.str() + "=" + path.string());
    if (setting.option == "alternate-loop-group-functions")
      command.emplace_back("-flow-ra-alternate-loop-group-distance=40");
    if (setting.option == "loop-capacity-reserve-functions")
      command.emplace_back("-flow-ra-loop-capacity-reserve=2");
  }
}

Choices selectLifetime(ArrayRef<Costs> candidates) {
  Choices choices;
  const auto &baseline = candidates.front();
  for (const auto &[name, base] : baseline) {
    const auto *best = &base;
    unsigned mode = 0;
    for (size_t index = 1; index < candidates.size(); ++index) {
      const auto found = candidates[index].find(name);
      if (found == candidates[index].end())
        continue;
      const auto &cost = found->second;
      if (cost.allowsLifetimeComparedTo(base) && cost.lifetimeRank() < best->lifetimeRank()) {
        best = &cost;
        mode = LifetimeTrials[index];
      }
    }
    choices.emplace(name, mode);
  }
  return choices;
}

Choices selectPhysical(ArrayRef<Costs> candidates) {
  Choices choices;
  const auto &baseline = candidates.front();
  for (const auto &[name, base] : baseline) {
    const auto *best = &base;
    unsigned mode = 0;
    for (size_t index = 1; index < candidates.size(); ++index) {
      const auto found = candidates[index].find(name);
      if (found == candidates[index].end())
        continue;
      const auto &cost = found->second;
      if (cost.allowsPhysicalComparedTo(base) && cost.physicalRank() < best->physicalRank()) {
        best = &cost;
        mode = PhysicalTrials[index];
      }
    }
    choices.emplace(name, mode);
  }
  return choices;
}

Choices trial(const Choices &functions, unsigned mode) {
  Choices choices;
  if (mode)
    for (const auto &[name, ignored] : functions)
      choices.emplace(name, mode);
  return choices;
}

} // namespace

void allocateThumb(ArrayRef<std::string> backend, StringRef plugin, const fs::path &ir,
                   const fs::path &output, const ThumbDiagnostics &diagnostics) {
  ScratchDirectory scratch(output.parent_path(), "thumb-allocation");
  const auto &root = scratch.path();
  const auto report = root / "allocation.jsonl";
  const auto trialObject = root / "trial.o";
  std::vector<std::string> command(backend.begin(), backend.end());
  command.insert(command.end(), Policy.begin(), Policy.end());
  const auto options = [&](const Choices &lifetime, const Choices &physical, bool physicalStage) {
    auto invocation = command;
    addChoices(invocation, root, lifetime, LifetimeSettings);
    if (physicalStage) {
      invocation.emplace_back("-flow-ra-share-frame-spill-recoveries");
      addChoices(invocation, root, physical, PhysicalSettings);
    }
    return invocation;
  };
  const auto compile = [&](const fs::path &path, const Choices &lifetime,
                           const Choices &physical, bool physicalStage, bool record) {
    auto invocation = options(lifetime, physical, physicalStage);
    if (record) {
      fs::remove(report);
      invocation.emplace_back("-flow-ra-report=" + report.string());
    }
    invocation.insert(invocation.end(), {"-filetype=obj", ir.string(), "-o", path.string()});
    runTool(invocation, root, plugin, true);
    return record ? loadCosts(path, report) : Costs{};
  };

  std::vector<Costs> lifetimes;
  lifetimes.push_back(compile(trialObject, {}, {}, false, true));
  const auto save = [&](const Choices &lifetime, const Choices &physical, bool physicalStage) {
    if (!diagnostics.report.empty())
      writeFile(diagnostics.report, fs::exists(report) ? readFile(report) : std::string());
    const auto snapshot = [&](StringRef stop, const fs::path &path) {
      if (path.empty())
        return;
      auto invocation = options(lifetime, physical, physicalStage);
      invocation.insert(invocation.end(), {"-stop-after=" + stop.str(), ir.string(), "-o", path.string()});
      runTool(invocation, root, plugin, true);
    };
    snapshot("machine-scheduler", diagnostics.scheduled);
    snapshot("stack-slot-coloring", diagnostics.spills);
  };
  if (lifetimes.front().empty()) {
    save({}, {}, false);
    fs::rename(trialObject, output);
    return;
  }
  Choices functions;
  for (const auto &[name, cost] : lifetimes.front())
    functions.emplace(name, 0);
  for (const auto mode : ArrayRef(LifetimeTrials).drop_front())
    lifetimes.push_back(compile(trialObject, trial(functions, mode), {}, false, true));
  const auto lifetime = selectLifetime(lifetimes);

  std::vector<Costs> physical;
  for (const auto mode : PhysicalTrials)
    physical.push_back(compile(trialObject, lifetime, trial(functions, mode), true, true));
  const auto placement = selectPhysical(physical);
  compile(output, lifetime, placement, true, !diagnostics.report.empty());
  save(lifetime, placement, true);
}

} // namespace llvm::project_flow
