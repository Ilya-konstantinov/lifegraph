#include "run.hpp"
#include "lifegraph/core/frontend.hpp"
#include "lifegraph/core/link.hpp"
#include "lifegraph/graph/report.hpp"
#include "report.hpp"
#include <filesystem>
namespace lifegraph::app {
using namespace lifegraph::core;
using Json = nlohmann::json;
Json run(const Json &request) {
  graph::Facts facts;
  Options options{request.at("shared_types").get<std::set<std::string>>()};
  Program program;
  const auto &units = request.at("units");
  if (!units.is_array() || units.empty())
    throw std::invalid_argument("Missing translation units");
  for (const auto &unit : units) {
    std::filesystem::current_path(unit.at("directory").get<std::string>());
    auto functions = extract(unit.at("source").get<std::string>(),
                             unit.at("flags").get<std::vector<std::string>>(),
                             options, &facts);
    linkInto(program, std::move(functions));
  }
  auto result = analyze(program, request.at("root").get<std::string>());
  auto output = report(program, result);
  output["skipped"] = request.value("skipped", Json::array());
  output["units"] = units.size();
  output["shared_types"] = options.sharedTypes;

  output["graph"] = graph::report(facts);
  return output;
}
} // namespace lifegraph::app
