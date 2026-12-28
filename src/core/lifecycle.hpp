#pragma once

#include "lifegraph/core/analysis.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {
// Execute selected constructors and their matching destructors on one fresh
// local object. These synthetic scenarios never participate in rewrite plans.
nlohmann::json lifecycleReport(const Program &, const Result &);
} // namespace lifegraph::core
