#include "report.hpp"
#include "lifegraph/core/link.hpp"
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
Json report(const Program &p, const Result &result) {
  Json rows = Json::array();
  std::size_t excluded = 0, conditional = 0;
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
                    {"max_alternatives", finding.maxAlternatives},
                    {"forgotten", finding.forgotten},
                    {"observations", observations},
                    {"points_to", finding.pointsTo}});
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
  return {{"schema", "lifegraph.core.v1"},
          {"ir", std::move(functions)},
          {"functions", std::move(rows)},
          {"plan", std::move(plan)}};
}
} // namespace lifegraph::app
