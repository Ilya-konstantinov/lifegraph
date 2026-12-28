#pragma once
#include "lifegraph/graph/model.hpp"
#include <map>
#include <nlohmann/json.hpp>
#include <set>

namespace lifegraph::graph {
struct FieldInfo {
  std::string name, location, source, target, relation;
  bool container = false;
  auto operator<=>(const FieldInfo &) const = default;
};
struct FieldUse {
  std::string location, function, kind, callee, calleeId;
  int parameter = -1;
  bool indirect = false;
  auto operator<=>(const FieldUse &) const = default;
};
using FieldParameter = std::pair<std::string, unsigned>;
struct FieldAudit {
  std::map<std::string, std::set<FieldInfo>> fields;
  std::map<std::string, std::set<FieldUse>> uses;
  std::map<FieldParameter, std::set<FieldUse>> effects;
  std::map<std::string, std::set<std::string>> bodies;
  std::set<std::string> unresolved;
};
nlohmann::json fieldAuditReport(const FieldAudit &, const Facts &,
                                bool partial);
} // namespace lifegraph::graph
