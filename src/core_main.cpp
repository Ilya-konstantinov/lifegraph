#include "lifegraph/core/analysis.hpp"
#include "lifegraph/core/frontend.hpp"
#include "lifegraph/core/link.hpp"
#include <filesystem>
#include <iostream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace {
using namespace lifegraph::core;
using Json = nlohmann::json;

std::string status(Status s) {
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
} // namespace
int main() {
  try {
    Json request;
    std::cin >> request;
    Options options{request.at("shared_types").get<std::set<std::string>>()};
    Program program;
    const auto &units = request.at("units");
    if (!units.is_array() || units.empty())
      throw std::invalid_argument("Missing translation units");
    for (const auto &unit : units) {
      std::filesystem::current_path(unit.at("directory").get<std::string>());
      auto functions =
          extract(unit.at("source").get<std::string>(),
                  unit.at("flags").get<std::vector<std::string>>(), options);
      linkInto(program, std::move(functions));
    }
    auto result = analyze(program, request.at("root").get<std::string>());
    auto output = report(program, result);
    output["skipped"] = request.value("skipped", Json::array());
    output["units"] = units.size();
    output["shared_types"] = options.sharedTypes;
    std::cout << output.dump() << '\n';
  } catch (const std::exception &e) {
    std::cerr << "Lifegraph core: " << e.what() << '\n';
    return 2;
  }
}
