#pragma once
#include "lifegraph/graph/analysis.hpp"
namespace lifegraph::graph {
struct Proposal {
  enum class Action { None, Weaken, Centralize, Incomplete };
  Action action = Action::None;
  Nodes fields, members;
};
// Review only. Check both the pre-exit live set and the post-release residual.
Proposal propose(const Snapshot &snapshot, const Lifetime &before);
} // namespace lifegraph::graph
