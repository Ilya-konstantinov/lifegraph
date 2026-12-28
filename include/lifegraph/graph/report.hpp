#pragma once
#include "lifegraph/graph/model.hpp"
#include <nlohmann/json.hpp>
namespace lifegraph::graph {
nlohmann::json report(const Snapshot &snapshot);
nlohmann::json report(const Facts &facts);
} // namespace lifegraph::graph
