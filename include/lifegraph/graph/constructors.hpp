#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace lifegraph::graph {
// Observed syntax only. A constructor or later method may overwrite the field.
struct ConstructorFact {
  std::string field, name, constructor, location, kind, origin;
  auto operator<=>(const ConstructorFact &) const = default;
};

nlohmann::json constructorReport(const std::vector<ConstructorFact> &facts);
} // namespace lifegraph::graph
