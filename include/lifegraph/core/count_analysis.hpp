#pragma once
#include "lifegraph/core/count.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {
struct CountState {
  BlockId block;
  unsigned original, edited;
  bool dead;
  auto operator<=>(const CountState &) const = default;
};
struct CountPlan {
  std::string status = "UNKNOWN", reason;
  std::set<std::string> remove;
  std::set<CountState> states;
  std::vector<BlockId> witness;
  std::size_t trials = 0, steps = 0;
};
CountPlan minimizeCounts(const CountModel &model);
nlohmann::json countModelReport(const CountModel &, const CountPlan &);
nlohmann::json countReport(const CountFacts &, const Program &,
                           const std::string &root);
} // namespace lifegraph::core
