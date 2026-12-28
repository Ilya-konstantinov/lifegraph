#pragma once
#include "lifegraph/graph/analysis.hpp"
#include <cstddef>

namespace lifegraph::graph {
struct Reclamation {
  std::string strategy = "blocked";
  bool verified = false;

  // Baseline after releasing every external owner simultaneously. Depth
  // counts rounds including the first deletion. Releases count strong
  // outgoing handles of deleted objects, including parallel handles.
  Groups layers;
  Nodes remainder;
  std::size_t depth = 0, peakWidth = 0, strongReleases = 0;

  // Alternative at the original snapshot, before releasing external owners.
  // Pin each member, clear the listed handles, then drop the pins.
  Nodes deferred;
  std::vector<Edge> cuts;
  Nodes reclaimed;
  std::vector<std::string> preconditions;
};

// Review only. As in evaluate(), malformed snapshots throw invalid_argument.
Reclamation reclaim(const Snapshot &snapshot);
} // namespace lifegraph::graph
