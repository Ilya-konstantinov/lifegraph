#pragma once

#include "lifegraph/core/analysis.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {
// A scoped review of compatible CFG proposals. No source change is authorized.
nlohmann::json jointReport(const Program &, const Result &);
} // namespace lifegraph::core
