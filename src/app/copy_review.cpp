#include "copy_review.hpp"
#include "../core/edit_replay.hpp"
#include "lifegraph/core/count_analysis.hpp"
#include "lifegraph/core/link.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace lifegraph::app {
using Json = nlohmann::json;
namespace {
struct Edit {
  std::size_t start, end;
  std::string replacement, strategy, location, function, variable;
};
Edit propose(const Json &site) {
  const bool linked = site.contains("replay_edit");
  const auto &range = site.at(linked ? "replay_edit" : "edit");
  bool rangeFor = range.at("kind") == "range_declaration";
  if (!rangeFor && range.at("kind") != "declaration")
    throw std::invalid_argument("Not a single declaration");
  bool asReference = site.contains("handle_reference") &&
                     site.at("handle_reference").at("status") == "REVIEW";
  if (!linked && !asReference && site.at("status") != "REVIEW")
    throw std::invalid_argument("Lifetime or API obstacles block this copy");
  for (auto &u : site.at("uses"))
    if (!linked && u.at("use").get<std::string>().starts_with("get_"))
      asReference = true;
  const auto rhs = site.at("source").get<std::string>();
  const auto var = site.at("variable").get<std::string>();
  if (rhs.empty() || var.empty() ||
      rhs.find_first_of("\r\n") != std::string::npos)
    throw std::invalid_argument("Unsupported copy expression");
  if (rangeFor)
    return {range.at("start"),
            range.at("end"),
            "const auto& " + var,
            "range_reference",
            site.at("location"),
            site.at("function"),
            var};
  return {range.at("start"),
          range.at("end"),
          asReference ? "const auto& " + var + " = " + rhs + ";"
                      : "auto* const " + var + " = (" + rhs + ").get();",
          asReference ? "handle_reference" : "pointee_borrow",
          site.at("location"),
          site.at("function"),
          var};
}
// Only measured use sites agree when both the AST usage walk and the CFG
// projection identify the same evaluated references of this declaration.
Json copyProjection(const core::Extraction &facts, const Json &site,
                    const core::Result &result) {
  core::CountModel model;
  model.id = site.at("function");
  model.location = site.at("location");
  model.resource = site.at("variable");
  model.mode = "stable_copy";
  model.reason = "missing copy CFG projection";
  bool found = false;
  for (const auto &candidate : facts.copyScopes) {
    if (model.location != candidate.location || model.id != candidate.id ||
        model.resource != candidate.resource)
      continue;
    if (found) {
      model.reason = "ambiguous copy CFG projection";
      break;
    }
    model = candidate;
    found = true;
  }
  std::multiset<std::string> reads, expected;
  for (const auto &u : site.at("uses"))
    if (u.at("use") != "unevaluated")
      expected.insert(u.at("location"));
  for (const auto &[_, block] : model.blocks) {
    for (const auto &event : block.events) {
      if (event.kind == "use")
        reads.insert(event.location);
      if (event.kind == "acquire" && event.location != model.location)
        model.reason = "mismatched copy acquisition";
    }
  }
  if (!result.findings.contains(model.id))
    model.reason = "copy outside selected entry functions";
  if (model.reason.empty() && reads != expected)
    model.reason = "evaluated uses differ between AST and CFG";
  auto plan = core::minimizeCounts(model);
  auto row = core::countModelReport(model, plan);
  row["expected_uses"] = expected;
  row["projected_uses"] = reads;
  row["source"] = site.at("source");
  row["assumptions"] = {
      "One independent owner of the same live object throughout each local "
      "lifetime",
      "The source slot and value remain stable, including across calls and "
      "other threads",
      "All other effects are preserved and independent of the transient count",
      "Only normal CFG paths, with no exception unwinding or nonlocal exit"};
  row["effects_to_review"] = site.at("effects");
  row["scope"] = "individual projected copy, conditioned on source stability";
  return row;
}
} // namespace
Json copyReview(const Json &request, const Json &report,
                const core::Extraction &facts, const core::Program &program,
                const core::Result &result, const core::Options &options) {
  core::Program rebuilt;
  std::vector<core::ReviewTarget> targets;
  Json rows = Json::array(), digests = Json::object(), scopes = Json::array();
  Json arguments = Json::array();
  std::map<std::string, std::vector<Edit>> edits;
  for (const auto &selection : request.at("copy_sites")) {
    auto key = selection.at("file").get<std::string>() + ":" +
               std::to_string(selection.at("line").get<unsigned>()) + ":";
    const Json *match = nullptr;
    for (const auto &row : report.at("copy_audit").at("copies")) {
      if (!row.at("location").get<std::string>().starts_with(key))
        continue;
      if (match)
        throw std::invalid_argument("Multiple copies at " + key);
      match = &row;
    }
    if (!match || (!match->contains("edit") && !match->contains("replay_edit")))
      throw std::invalid_argument("No eligible editable copy at " + key);
    auto path = selection.at("file").get<std::string>();
    const bool linked = match->contains("replay_edit");
    if (match->at(linked ? "replay_edit" : "edit").at("file") != path ||
        !facts.reviewSources.contains(path) ||
        facts.reviewSources.at(path).empty())
      throw std::invalid_argument("Expected the selected main file at " + key);
    if (std::ranges::find(report.at("conflicting_functions"),
                          match->at("function")) !=
        report.at("conflicting_functions").end())
      throw std::invalid_argument("Ambiguous function body at " + key);
    auto declaration = propose(*match);
    if (linked) {
      for (const auto &arg : match->at("replay_edit").at("arguments"))
        edits[path].push_back({arg.at("start"), arg.at("end"),
                               declaration.variable, "get_argument",
                               arg.at("location"), declaration.function,
                               declaration.variable});
    }
    edits[path].push_back(std::move(declaration));
    if (!facts.stableCopies.empty())
      scopes.push_back(copyProjection(facts, *match, result));
  }
  for (auto &[file, changes] : edits) {
    auto original = facts.reviewSources.at(file);
    digests[file] = core::sourceDigest(original);
    auto edited = original;
    std::ranges::sort(changes, std::greater{}, &Edit::start);
    std::size_t limit = original.size();
    for (const auto &e : changes) {
      bool argument = e.strategy == "get_argument";
      if (e.end > limit || e.start >= e.end ||
          (!argument && e.strategy != "range_reference" &&
           original.at(e.end - 1) != ';'))
        throw std::invalid_argument("Overlapping or stale source locations");
      auto previous = original.substr(e.start, e.end - e.start);
      if (e.strategy == "range_reference" && !previous.ends_with(e.variable))
        throw std::invalid_argument("Stale range variable");
      if (previous.find_first_of("\r\n") != std::string::npos)
        throw std::invalid_argument("Multiline copy declaration");
      if (argument && previous != e.variable + ".get()")
        throw std::invalid_argument("Stale pointer argument");
      if (!argument)
        targets.push_back({e.function, e.variable, e.location, e.strategy});
      auto &changeset = argument ? arguments : rows;
      changeset.push_back({{"file", file},
                           {"function", e.function},
                           {"variable", e.variable},
                           {"location", e.location},
                           {"start", e.start},
                           {"end", e.end},
                           {"old", previous},
                           {"new", e.replacement},
                           {"strategy", e.strategy}});
      edited.replace(e.start, e.end - e.start, e.replacement);
      limit = e.start;
    }
    bool checked = false;
    for (auto &unit : request.at("units")) {
      if (unit.at("source") != file)
        continue;
      std::filesystem::current_path(unit.at("directory").get<std::string>());
      auto definitions = core::checkSource(
          file, edited, unit.at("flags").get<std::vector<std::string>>(),
          options);
      std::multiset<std::string> ids;
      for (const auto &fn : definitions)
        ids.insert(fn.id);
      if (ids != facts.reviewDefinitions.at(file))
        throw std::invalid_argument(
            "Edited C++ changed the function inventory: " + file);
      core::linkInto(rebuilt, std::move(definitions),
                     core::ConflictPolicy::QuarantineHeader);
      checked = true;
    }
    if (!checked)
      throw std::invalid_argument("Missing translation unit for " + file);
    std::ifstream in(file, std::ios::binary);
    if (!in || std::string(std::istreambuf_iterator<char>(in), {}) != original)
      throw std::runtime_error("Source changed during analysis: " + file);
  }
  auto replay = core::replayReview(program, result, rebuilt, targets);
  bool checked = replay.at("status") == "CHECKED";
  if (!arguments.empty() && !checked)
    throw std::invalid_argument(
        "Pointer arguments require linked lifetime replay: " +
        replay.at("reason").get<std::string>());
  Json output = {{"status", "REVIEW"},
                 {"argument_edits", std::move(arguments)},
                 {"parsed", true},
                 {"lifetime", checked ? "CHECKED" : "UNPROVEN"},
                 {"replay", std::move(replay)},
                 {"sha256", std::move(digests)},
                 {"edits", std::move(rows)}};
  if (!facts.stableCopies.empty())
    output["stable_copies"] = std::move(scopes);
  return output;
}
} // namespace lifegraph::app
