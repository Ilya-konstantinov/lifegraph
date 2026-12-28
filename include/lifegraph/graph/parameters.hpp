#pragma once

#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>

namespace lifegraph::graph {
using ParameterId =
    std::pair<std::string, unsigned>; // function USR, argument index
struct Parameter {
  std::string name, location, parameter, type, passing;
  std::set<std::pair<std::string, std::string>> uses; // site, use
  std::set<ParameterId> forwards;
  std::set<std::string> blockers, hazards;
  bool observes = false, nullable = false;
};
struct ParameterFacts {
  std::map<ParameterId, Parameter> definitions;
  // A call or address use can precede the definition, even across TUs.
  std::map<ParameterId, std::set<std::pair<std::string, std::string>>> calls;
  std::set<std::string> addressed;
};
nlohmann::json parameterReport(const ParameterFacts &facts);
} // namespace lifegraph::graph
