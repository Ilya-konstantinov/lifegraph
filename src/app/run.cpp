#include "run.hpp"
#include "lifegraph/core/frontend.hpp"
#include "lifegraph/core/link.hpp"
#include "lifegraph/graph/protocol_report.hpp"
#include "lifegraph/graph/report.hpp"
#include "report.hpp"
#include <filesystem>
namespace lifegraph::app {
using namespace lifegraph::core;
using Json = nlohmann::json;
Json run(const Json &request) {
  Extraction extraction;
  auto &facts = extraction.graphFacts;
  Options options{request.at("shared_types").get<std::set<std::string>>()};
  Program program;
  const auto &units = request.at("units");
  if (!units.is_array() || units.empty())
    throw std::invalid_argument("Missing translation units");
  for (const auto &unit : units) {
    std::filesystem::current_path(unit.at("directory").get<std::string>());
    auto functions = extract(unit.at("source").get<std::string>(),
                             unit.at("flags").get<std::vector<std::string>>(),
                             options, &extraction);
    linkInto(program, std::move(functions));
  }
  auto result = analyze(program, request.at("root").get<std::string>());
  auto output = report(program, result);
  output["skipped"] = request.value("skipped", Json::array());
  output["units"] = units.size();
  output["shared_types"] = options.sharedTypes;

  for (const auto &[id, finding] : result.findings)
    if (finding.status == Status::Live || finding.status == Status::Conditional)
      facts.snapshots.insert(facts.snapshots.end(), finding.snapshots.begin(),
                             finding.snapshots.end());
  output["graph"] = graph::report(facts);
  output["constructors"] = graph::constructorReport(extraction.constructors);
  output["shutdown"] = Json::array();
  for (const auto &[id, model] : extraction.protocols) {
    if (!result.findings.contains(id))
      continue;
    auto &fn = program.functions.at(id);
    Json row;
    try {
      row = graph::protocolReport(graph::checkProtocol(model));
    } catch (const std::invalid_argument &err) {
      row = {{"status", "unknown"}, {"reason", err.what()}};
    }
    row["function"] = id;
    row["name"] = fn.name;
    row["location"] = fn.location;
    row["before"] = model.before;
    row["events"] = Json::array();
    for (const auto &event : model.events) {
      Json item = {{"id", event.id}, {"kind", event.kind}};
      if (!event.callback.empty())
        item["callback"] = event.callback;
      if (!event.field.empty())
        item["field"] = event.field;
      if (!event.uses.empty())
        item["uses"] = event.uses;
      row["events"].push_back(std::move(item));
    }
    output["shutdown"].push_back(std::move(row));
  }
  return output;
}
} // namespace lifegraph::app
