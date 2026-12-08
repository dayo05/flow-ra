#include "AArch64Placement.h"
#include "../AArch64AssemblyCost.h"
#include "StaticCost.h"
#include "ToolProcess.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cstdlib>
#include <array>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace llvm::project_flow {
namespace fs = std::filesystem;
namespace {

struct Policy {
  bool reserved = false;
  bool grouped = false;
  bool repair = false;
  int order = 0;
  int reloadLead = 0;
  bool reloadRecolor = false;
  bool hasPlacement = true;
};
using Choices = std::map<std::string, Policy>;

struct Report {
  bool linkCompared;
  bool linkReserved;
  bool linkUsed;
  double spill;
  int stores;
  int reloads;
  int advanced;
};

struct Candidate {
  fs::path path;
  std::map<std::string, Report> reports;
  Choices choices;
};

std::string serialise(const Choices &choices) {
  json::Object data;
  for (const auto &[name, policy] : choices) {
    json::Object row;
    if (policy.hasPlacement) {
      row["reserved"] = policy.reserved;
      row["grouped"] = policy.grouped;
      row["repair"] = policy.repair;
      row["order"] = policy.order;
    }
    if (policy.reloadLead) {
      row["reload_lead"] = policy.reloadLead;
      row["reload_recolor"] = policy.reloadRecolor;
    }
    data[name] = std::move(row);
  }
  std::string text;
  raw_string_ostream stream(text);
  stream << json::Value(std::move(data));
  return text;
}

Candidate compile(ArrayRef<std::string> command, StringRef plugin, const fs::path &ir,
                  const fs::path &object, const Choices &choices = {}) {
  fs::path report = object;
  report.replace_extension(".jsonl");
  std::vector<std::string> args(command.begin(), command.end());
  args.push_back("-flow-ra-report=" + report.string());
  if (!choices.empty()) {
    fs::path preferences = object;
    preferences.replace_extension(".link.json");
    writeFile(preferences, serialise(choices));
    args.push_back("-flow-ra-arm64-link-overrides=" + preferences.string());
  }
  args.insert(args.end(), {"-filetype=obj", ir.string(), "-o", object.string()});
  runTool(args, object.parent_path(), plugin);
  Candidate result{object, {}, choices};
  if (!fs::is_regular_file(report))
    return result;
  const std::string bytes = readFile(report);
  StringRef lines(bytes);
  while (!lines.empty()) {
    auto [line, rest] = lines.split('\n');
    lines = rest;
    auto row = json::parse(line);
    if (!row) {
      consumeError(row.takeError());
      throw std::runtime_error("invalid allocator report");
    }
    const auto *record = row->getAsObject();
    if (!record || !record->getString("name"))
      throw std::runtime_error("missing allocator report function name");
    result.reports[record->getString("name")->str()] = {
        record->getBoolean("arm64_link_compared").value_or(false),
        record->getBoolean("arm64_link_reserved").value_or(false),
        record->getBoolean("arm64_link_used").value_or(false),
        record->getNumber("arm64_spill_traffic_cost").value_or(0),
        int(record->getInteger("spill_stores").value_or(0)), int(record->getInteger("reloads").value_or(0)),
        int(record->getInteger("arm64_advanced_reloads").value_or(0))};
  }
  return result;
}

AArch64Assembly disassemble(const AArch64StaticCostModel &model, const fs::path &object,
                            const std::string &name) {
  auto assembly = model.loadFunction(object, name);
  if (assembly.words.empty() || assembly.words.size() > 384)
    throw std::runtime_error("unsupported instruction stream");
  return assembly;
}

// Price one function from its already-disassembled words. Values come from the
// target's scheduling model queried in this process, so a candidate is scored
// without starting llvm-mca or llvm-objdump.
AArch64AssemblyCost estimate(const AArch64StaticCostModel &model,
                             const AArch64Assembly &assembly) {
  return model.priceAssembly(assembly);
}

Policy preference(const Candidate &candidate, const std::string &name, bool reserved = false) {
  const auto chosen = candidate.choices.find(name);
  return chosen != candidate.choices.end() ? chosen->second : Policy{reserved};
}

using Early = std::array<double, 5>;

} // namespace

void allocateAArch64(ArrayRef<std::string> backend, StringRef plugin, StringRef cpu,
                     const fs::path &ir, const fs::path &output, const fs::path &report) {
  const auto saveReport = [&](fs::path object) {
    if (report.empty())
      return;
    object.replace_extension(".jsonl");
    writeFile(report, fs::is_regular_file(object) ? readFile(object) : "");
  };
  std::vector<Candidate> candidates{compile(backend, plugin, ir, output)};
  std::map<std::string, bool> eligible;
  for (const auto &[name, report] : candidates.front().reports)
    if (report.linkCompared)
      eligible[name] = report.linkReserved;
  if (eligible.empty()) {
    saveReport(output);
    return;
  }

  const auto scratch = output.parent_path();
  // Every price below comes from this process' scheduling model, so the only
  // requirement is that the model initialised.
  const AArch64StaticCostModel staticCost(cpu);
  const bool model = staticCost.valid();
  // Order and repair interact weakly: the static model's stack-delay term is
  // dominated by the reload lead, which is tuned separately below. Drop the
  // duplicate leading orders explored by the older 28-candidate sweep.
  static const std::array<std::pair<bool, int>, 5> allAlternatives{{{false, 0}, {true, 0},
      {false, 1}, {false, 2}, {true, 1}}};
  // The trial sweep is the dominant compile-time cost: each alternative
  // re-runs the whole backend. FLOW_RA_AARCH64_TRIALS trims it for
  // experiments without changing the default search.
  unsigned trialLimit = allAlternatives.size();
  if (const char *limit = std::getenv("FLOW_RA_AARCH64_TRIALS"))
    trialLimit = std::clamp<unsigned>(unsigned(std::atoi(limit)), 1, allAlternatives.size());
  const ArrayRef<std::pair<bool, int>> alternatives(allAlternatives.data(), trialLimit);
  for (unsigned i = 0; i < (model ? alternatives.size() : 1); ++i) {
    const auto [repair, order] = alternatives[i];
    for (bool reserved : {false, true})
      for (bool grouped : {false, true}) {
        Choices choices;
        for (const auto &[name, state] : eligible)
          choices[name] = {reserved, grouped, repair, order};
        const auto suffix = std::to_string(reserved) + std::to_string(grouped) +
                            std::to_string(repair) + std::to_string(order);
        try {
          candidates.push_back(compile(backend, plugin, ir, scratch / ("trial-" + suffix + ".o"), choices));
        } catch (const std::runtime_error &) {
          // A trial can run out of legal physical homes under its constraints.
        }
      }
  }

  std::map<std::string, unsigned> winners;
  for (const auto &entry : eligible) {
    const auto &name = entry.first;
    const bool reserved = entry.second;
    const auto baseCost = [&](unsigned i) {
      const auto &record = candidates[i].reports.at(name);
      const auto policy = preference(candidates[i], name, reserved);
      return std::tuple(record.spill + 4 * record.linkUsed, record.linkUsed,
                        i != 0, policy.grouped, policy.reserved != reserved);
    };
    unsigned baseline = 0;
    for (unsigned i = 1; i < candidates.size(); ++i) {
      const auto policy = preference(candidates[i], name, reserved);
      if (!policy.repair && policy.order == 0 && candidates[i].reports.count(name) &&
          baseCost(i) < baseCost(baseline))
        baseline = i;
    }
    winners[name] = baseline;
    if (!model)
      continue;
    try {
      const auto baselineAssembly = disassemble(staticCost, candidates[baseline].path, name);
      using Rank = std::tuple<double, double, double, double, bool, bool>;
      std::optional<Rank> best;
      unsigned chosen = baseline;
      std::map<std::vector<std::uint32_t>, std::pair<AArch64AssemblyCost, double>> cache;
      const auto &baselineRecord = candidates[baseline].reports.at(name);
      const unsigned baselineSaves = staticCost.calleeSavedSaves(baselineAssembly);
      for (unsigned i = 0; i < candidates.size(); ++i) {
        const auto &candidate = candidates[i];
        const auto &candidateRecord = candidate.reports.at(name);
        // A candidate that spills more than the verified baseline only wins by
        // paying in runtime, and the static model cannot see that. Keep the
        // search confined to plans that do not add spill traffic.
        if (i != baseline &&
            (candidateRecord.stores > baselineRecord.stores ||
             candidateRecord.reloads > baselineRecord.reloads))
          continue;
        const auto assembly = disassemble(staticCost, candidate.path, name);
        auto [found, fresh] = cache.try_emplace(assembly.words);
        if (fresh) {
          found->second = {estimate(staticCost, assembly),
                           staticCost.spillPosition(assembly.words, assembly)};
        }
        const auto &[cost, position] = found->second;
        const auto &record = candidate.reports.at(name);
        const double link = (record.stores || record.reloads ? 1.0 : 0.75) * record.linkUsed;
        // Opening a callee-saved register is a first-use cost the allocator
        // report does not see: the value is never spilled, it only adds a pair
        // to the prologue and a restore to every exit. A plan that widens the
        // saved set that way is not cheaper, however good its throughput sum
        // looks, so the term dominates and the tie-break below keeps the
        // verifier's own preference.
        const unsigned saves = staticCost.calleeSavedSaves(assembly);
        const bool widerSave = saves > baselineSaves;
        const Rank rank{widerSave ? 1e6 * double(saves - baselineSaves) : 0.0,
                        cost.throughput + 2 * position + link + record.spill / 16 + 0.5 * cost.stackDelay,
                        cost.cycles, cost.microOps, preference(candidate, name).order != 1,
                        assembly.words != baselineAssembly.words};
        if (!best || rank < *best) {
          best = rank;
          chosen = i;
        }
      }
      winners[name] = chosen;
    } catch (const std::exception &) {
      // Keep the verified baseline if a comparison cannot be modeled.
    }
  }

  if (model) {
    const auto earlyCost = [&](const Candidate &candidate, const std::string &name) -> Early {
      const auto assembly = disassemble(staticCost, candidate.path, name);
      const auto cost = estimate(staticCost, assembly);
      return {cost.throughput + 0.5 * cost.stackDelay, cost.cycles, double(assembly.words.size()),
              cost.microOps, cost.reloadDelay};
    };
    Choices original;
    std::map<std::string, Early> delayed;
    for (const auto &[name, index] : winners) {
      const auto &winner = candidates[index];
      if (winner.choices.count(name))
        original[name] = winner.choices.at(name);
      if (!winner.reports.at(name).reloads)
        continue;
      try {
        const auto cost = earlyCost(winner, name);
        if (cost.back() > 0)
          delayed[name] = cost;
      } catch (const std::exception &) {
      }
    }
    for (const auto &[distance, recolor] : {std::pair(4, false), {2, false}, {4, true}}) {
      std::vector<std::string> active;
      for (const auto &[name, costs] : delayed)
        if (costs.back() > 0)
          active.push_back(name);
      if (active.empty())
        break;
      Choices trial = original;
      for (const auto &name : active) {
        if (!original.count(name))
          trial[name].hasPlacement = false;
        trial[name].reloadLead = distance;
        trial[name].reloadRecolor = recolor;
      }
      const auto file = scratch / ("reload-lead-" + std::to_string(distance) + "-" + std::to_string(recolor) + ".o");
      try {
        candidates.push_back(compile(backend, plugin, ir, file, trial));
      } catch (const std::runtime_error &) {
        continue;
      }
      for (const auto &name : active) {
        const auto &candidate = candidates.back();
        if (!candidate.reports.count(name) || !candidate.reports.at(name).advanced)
          continue;
        try {
          const auto now = earlyCost(candidate, name);
          const auto &before = delayed[name];
          bool nonWorse = std::equal(now.begin(), now.end() - 1, before.begin(), std::less_equal<double>());
          if (nonWorse && now.back() < before.back()) {
            winners[name] = candidates.size() - 1;
            delayed[name] = now;
          }
        } catch (const std::exception &) {
        }
      }
    }
  }

  std::set<unsigned> used;
  for (const auto &[name, index] : winners)
    used.insert(index);
  if (used.size() == 1) {
    const auto &winner = candidates[*used.begin()].path;
    saveReport(winner);
    if (winner != output)
      fs::rename(winner, output);
    return;
  }
  Choices preferred;
  for (const auto &[name, index] : winners)
    if (candidates[index].choices.count(name))
      preferred[name] = candidates[index].choices.at(name);
  const auto selected = scratch / "selected.o";
  compile(backend, plugin, ir, selected, preferred);
  saveReport(selected);
  fs::rename(selected, output);
}

} // namespace llvm::project_flow
