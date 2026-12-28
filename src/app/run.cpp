#include "run.hpp"
#include "copy_review.hpp"
#include "lifegraph/core/count_analysis.hpp"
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
  if (request.contains("copy_sites"))
    for (auto &site : request.at("copy_sites"))
      extraction.reviewSources.try_emplace(site.at("file").get<std::string>());
  if (request.value("assume_stable_copies", false))
    for (auto &site : request.at("copy_sites"))
      extraction.stableCopies[site.at("file").get<std::string>()].insert(
          site.at("line").get<unsigned>());
  auto &facts = extraction.graphFacts;
  if (request.contains("contracts"))
    extraction.contracts = request.at("contracts");
  Options options{request.at("shared_types").get<std::set<std::string>>()};
  Program program;
  const auto &units = request.at("units");
  if (!units.is_array() || units.empty())
    throw std::invalid_argument("Missing translation units");
  for (const auto &unit : units) {
    std::filesystem::current_path(unit.at("directory").get<std::string>());
    auto source = unit.at("source").get<std::string>();
    auto functions =
        extract(source, unit.at("flags").get<std::vector<std::string>>(),
                options, &extraction);
    if (extraction.reviewSources.contains(source)) {
      auto &definitions = extraction.reviewDefinitions[source];
      for (const auto &fn : functions)
        definitions.insert(fn.id);
    }
    linkInto(program, std::move(functions), ConflictPolicy::QuarantineHeader);
  }
  auto result = analyze(program, request.at("root").get<std::string>());
  auto output = report(program, result);
  output["skipped"] = request.value("skipped", Json::array());
  output["units"] = units.size();
  output["entry_scope"] = {{"root", request.at("root")},
                           {"definitions", program.functions.size()},
                           {"selected", result.findings.size()}};
  output["conflicting_functions"] = program.conflicts;
  const bool partial = !output["skipped"].empty() || !program.conflicts.empty();
  output["shared_types"] = options.sharedTypes;

  for (const auto &[id, finding] : result.findings)
    if (finding.status == Status::Live || finding.status == Status::Conditional)
      facts.snapshots.insert(facts.snapshots.end(), finding.snapshots.begin(),
                             finding.snapshots.end());
  if (!extraction.contracts.is_null()) {
    output["counts"] = countReport(extraction.counts, program,
                                   request.at("root").get<std::string>());
    output["counts"]["contracts"] = extraction.contracts;
    output["counts"]["partial"] = partial;
  }
  output["graph"] = graph::report(facts);
  output["constructors"] = graph::constructorReport(extraction.constructors);
  output["manual"] = graph::manualReport(extraction.manual, partial);
  output["field_audit"] =
      graph::fieldAuditReport(extraction.fieldAudit, facts, partial);
  output["copy_audit"] = graph::copyAuditReport(extraction.copies);
  output["parameters"] = graph::parameterReport(extraction.parameters);
  output["shutdown"] = Json::array();
  for (const auto &[id, model] : extraction.protocols) {
    if (!result.findings.contains(id) || program.conflicts.contains(id))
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
  if (!extraction.reviewSources.empty())
    output["copy_review"] =
        copyReview(request, output, extraction, program, result, options);
  return output;
}
} // namespace lifegraph::app
