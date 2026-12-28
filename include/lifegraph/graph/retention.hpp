#pragma once

#include "lifegraph/graph/analysis.hpp"
#include <cstddef>
#include <optional>

namespace lifegraph::graph {
struct RetentionWitness {
  Edge edge; // Edited instance, including its non-owning relation.
  Nodes held, alive;
};
struct RetentionField {
  std::size_t instances = 0;
  std::optional<RetentionWitness> witness;
};
struct RetentionReport {
  std::string function, location;
  Relation replacement = Relation::Weak;
  std::size_t strongBefore = 0, strongAfter = 0;
  Nodes aliveBefore, aliveAfter; // With the original external owners.
  Nodes survivors;               // After edits, with no external owners.
  std::map<std::string, RetentionField> fields;
};

// Replace all matching shared edges simultaneously, matching USRs against
// Edge::location. After releasing all original owners, could a field's
// source survive its target? A witness minimizes the number of extra owners.
// A missing witness concerns only the supplied snapshot. See docs/retention.md.
RetentionReport checkRetention(const Snapshot &, const Nodes &fields,
                               Relation replacement);
} // namespace lifegraph::graph
