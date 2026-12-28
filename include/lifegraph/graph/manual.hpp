#pragma once

#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

namespace lifegraph::graph {
// All identities are USRs (plus a TU suffix for internal linkage). Event
// order is lexical within a definition, not an execution trace.
struct ManualEvent {
  std::string field, kind, value, location, path, via;
  bool operator==(const ManualEvent &) const = default;
};
struct ManualMethod {
  std::string name, role, declaration, definition;
  bool deleted = false;
  std::vector<ManualEvent> events;
};
struct ManualField {
  std::string name, location, access, pointee;
  bool restricted = false;
};
struct ManualOwner {
  std::string name;
  std::map<std::string, ManualField> fields;
  std::map<std::string, ManualMethod> methods;
  std::map<std::string, std::string> special;
  std::set<std::string> gaps;
};
using ManualFacts = std::map<std::string, ManualOwner>;
nlohmann::json manualReport(const ManualFacts &, bool skipped);
} // namespace lifegraph::graph
