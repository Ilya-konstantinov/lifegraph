#include "lifegraph/graph/report.hpp"
#include "../core/joint.hpp"
#include "../core/lifecycle.hpp"
#include "../core/release_plan.hpp"
#include "lifegraph/core/link.hpp"
#include "lifegraph/core/liveness.hpp"
#include "lifegraph/graph/retention.hpp"
#include "report.hpp"
namespace lifegraph::app {

using namespace lifegraph::core;
using Json = nlohmann::json;

static std::string status(Status s) {
  switch (s) {
  case Status::Live:
    return "LIVE";
  case Status::Invalid:
    return "INVALID";
  case Status::Maybe:
    return "MAYBE";
  case Status::Conditional:
    return "CONDITIONAL";
  case Status::Unknown:
    return "UNKNOWN";
  }
  throw std::logic_error("Invalid finding");
}
static const char *stage(StopStage stage) {
  switch (stage) {
  case StopStage::Definition:
    return "definition";
  case StopStage::Operation:
    return "operation";
  case StopStage::Link:
    return "link";
  case StopStage::Input:
    return "input";
  case StopStage::Execution:
    return "execution";
  case StopStage::Budget:
    return "budget";
  }
  throw std::logic_error("Invalid stop stage");
}

Json report(const Program &p, const Result &result) {
  Json rows = Json::array();
  std::size_t excluded = 0, conditional = 0;
  std::map<std::string, std::size_t> statuses, stops;
  std::size_t inCallees = 0;
  for (const auto &[id, finding] : result.findings) {
    Json observations = Json::array();
    for (const auto &o : finding.observations)
      observations.push_back({{"location", o.location},
                              {"action", o.action},
                              {"object", o.object},
                              {"live", o.live},
                              {"path", o.path}});
    const auto &fn = p.functions.at(id);
    rows.push_back({{"id", id},
                    {"name", fn.name},
                    {"location", fn.location},
                    {"status", status(finding.status)},
                    {"reason", finding.reason},
                    {"paths", finding.paths},
                    {"states", finding.states},
                    {"merged", finding.merged},
                    {"merged_blocks", finding.mergedBlocks},
                    {"refined_branches", finding.refined},
                    {"max_alternatives", finding.maxAlternatives},
                    {"forgotten", finding.forgotten},
                    {"observations", observations},
                    {"points_to", finding.pointsTo}});
    auto &row = rows.back();
    ++statuses[status(finding.status)];
    if (finding.stop) {
      const auto &stop = *finding.stop;
      ++stops[stage(stop.stage)];
      inCallees += stop.frames.size() > 1;
      row["first_stop"] = {{"stage", stage(stop.stage)},
                           {"location", stop.location},
                           {"detail", stop.detail},
                           {"frames", stop.frames}};
    }
    row["control_classes"] = Json::array();
    for (auto [block, representative] : controlClasses(fn))
      row["control_classes"].push_back({block, representative});
    row["controls"] = finding.controls;
    row["input_fields"] = finding.inputFields;
    row["nonnull_suffices"] = finding.nonnullSuffices;
    row["heap_outcomes"] = Json::array();
    for (const auto &heap : finding.outcomes) {
      auto value = graph::report(heap);
      if (finding.status == Status::Unknown ||
          finding.status == Status::Maybe || finding.status == Status::Invalid)
        value["proposal"] = nullptr;
      row["heap_outcomes"].push_back(std::move(value));
    }
    if (finding.placement.checked) {
      const auto &layout = finding.placement;
      Json sizes = Json::object();
      for (const auto &[obj, value] : finding.layouts)
        sizes[obj] = {{"size", value.size}, {"alignment", value.alignment}};
      rows.back()["placement"] = {{"checked", true},
                                  {"objects", std::move(sizes)},
                                  {"conflicts", finding.conflicts},
                                  {"bytes", layout.bytes},
                                  {"baseline", layout.baseline},
                                  {"offsets", layout.offsets}};
    }
    if (finding.status == Status::Conditional)
      ++conditional;
    else if (finding.status != Status::Live)
      ++excluded;
  }
  const auto &s = result.selection;
  Json plan = {{"status", result.replayed ? "CHECKED" : "UNKNOWN"},
               {"reason", result.reason},
               {"labels", result.labels},
               {"kept", s.kept},
               {"borrowed", s.borrowed},
               {"requirements", result.requirements},
               {"states", s.states},
               {"replayed", result.replayed},
               {"excluded_entries", excluded},
               {"conditional_entries", conditional}};
  if (result.replayed)
    plan["reason"] = "Scoped to completed paths and entry assumptions. Review "
                     "before changing C++.";
  Json functions = Json::array();
  for (const auto &[_, f] : p.functions)
    functions.push_back(encode(f));
  auto encodePlan = [&](const FieldPlan &fp, const std::string &key) {
    Json fields = {{"status", fp.weaken.empty() ? "UNKNOWN" : "REVIEW"},
                   {key, fp.weaken},
                   {"reason", fp.reason},
                   {"replays", fp.replays},
                   {"entries", fp.entries},
                   {"excluded", fp.excluded},
                   {"unresolved", fp.unresolved},
                   {"blocked", fp.blocked},
                   {"rejected_entry", fp.witness}};
    Json checks = Json::array();
    const auto kind =
        key == "borrow" ? graph::Relation::Borrow : graph::Relation::Weak;
    for (const auto &id : fp.entries) {
      for (const auto &s : result.findings.at(id).snapshots) {
        Sites present;
        for (const auto &edge : s.edges)
          if (edge.relation == graph::Relation::Shared &&
              fp.weaken.contains(edge.location))
            present.insert(edge.location);
        if (present.empty())
          continue;
        const auto check = graph::checkRetention(s, present, kind);
        for (const auto &[field, info] : check.fields) {
          Json row = {
              {"function", id},
              {"field", field},
              {"instances", info.instances},
              {"unchanged_live_set", check.aliveBefore == check.aliveAfter},
              {"survivors", check.survivors},
              {"witness", nullptr}};
          if (info.witness) {
            const auto &w = *info.witness;
            row["witness"] = {{"held", w.held},
                              {"alive", w.alive},
                              {"source", w.edge.source},
                              {"target", w.edge.target},
                              {"outcome", key == "borrow" ? "expired_borrow"
                                                          : "lock_expires"}};
          }
          checks.push_back(std::move(row));
        }
      }
    }
    fields["external_owners"] = std::move(checks);
    return fields;
  };
  return {{"schema", "lifegraph.core.v1"},
          {"entry_coverage",
           {{"statuses", statuses},
            {"unknown_by_stage", stops},
            {"unknown_in_callees", inCallees}}},
          {"joint_plan", jointReport(p, result)},
          {"lifecycle", lifecycleReport(p, result)},
          {"release_plan", releasePlan(p, result)},
          {"field_plan", encodePlan(result.fieldPlan, "weaken")},
          {"borrow_plan", encodePlan(result.borrowPlan, "borrow")},
          {"ir", std::move(functions)},
          {"functions", std::move(rows)},
          {"plan", std::move(plan)}};
}
} // namespace lifegraph::app
