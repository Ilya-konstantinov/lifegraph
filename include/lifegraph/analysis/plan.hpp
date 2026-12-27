#pragma once

#include <string>
#include <utility>
#include <vector>

namespace lifegraph::analysis {

using Order = std::vector<std::string>;
using Constraints = std::vector<std::pair<std::string, std::string>>;

struct Plan {
  Order order, cycle;
};

// Each (a, b) means destroy a before b. Choose the earliest ready item in
// preferred at every step. A cycle invalidates the entire proposed order.
Plan plan(const Order &preferred, const Constraints &before);

} // namespace lifegraph::analysis
