#pragma once
#include "lifegraph/core/analysis.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {
struct ReviewTarget {
  std::string function, variable, location, strategy;
};

nlohmann::json replayReview(const Program &program, const Result &result,
                            const Program &rebuilt,
                            const std::vector<ReviewTarget> &targets);
} // namespace lifegraph::core
