#pragma once
#include "lifegraph/core/analysis.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {
// Order-only changes to compiler-generated member cleanup in the finite
// interpretation. Explicit resets, destructor bodies and locks stay in place.
nlohmann::json releasePlan(const Program &, const Result &);
} // namespace lifegraph::core
