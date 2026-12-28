#pragma once

#include <cstddef>
#include <set>
#include <string>

namespace lifegraph::core {

using Sites = std::set<std::string>;
using Constraints = std::set<Sites>;

struct Selection {
  bool optimal = false;
  Sites kept, borrowed;
  std::size_t states = 0;
};

// Each row lists interchangeable owner sites. At least one site in every
// row must stay an owner. Invalid inputs and budget exhaustion retain all
// sites.
Selection selectOwners(const Sites &candidates,
                       const Constraints &requirements);

// Replay the partition and coverage against the original site identities.
// This checks feasibility, not the solver's claim of minimum cost.
bool verifyOwners(const Sites &candidates, const Constraints &requirements,
                  const Selection &selection);

} // namespace lifegraph::core
