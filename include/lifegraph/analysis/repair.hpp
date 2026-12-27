#pragma once

#include "lifegraph/analysis/plan.hpp"
#include <cstddef>
#include <vector>

namespace lifegraph::analysis {

struct Repair {
  std::vector<std::size_t> removed; // Zero-based indices into before.
  Order order;
  bool exhausted;
};

// Find a minimum set of removable edges that makes the order feasible.
// On budget exhaustion, never return an unproven minimum.
Repair repair(const Order &preferred, const Constraints &before,
              const std::vector<bool> &removable);

} // namespace lifegraph::analysis
