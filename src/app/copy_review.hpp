#pragma once
#include "lifegraph/core/analysis.hpp"
#include "lifegraph/core/frontend.hpp"

namespace lifegraph::app {
// Return only proposed edits. Source text stays internal to the native
// process, and the launcher checks the old line before emitting a diff.
nlohmann::json copyReview(const nlohmann::json &request,
                          const nlohmann::json &report,
                          const core::Extraction &facts, const core::Program &,
                          const core::Result &, const core::Options &);
} // namespace lifegraph::app
