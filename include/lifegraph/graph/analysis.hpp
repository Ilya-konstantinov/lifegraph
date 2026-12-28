#pragma once
#include "lifegraph/graph/model.hpp"
#include <map>
#include <set>

namespace lifegraph::graph {
using Nodes = std::set<std::string>;
using Groups = std::vector<Nodes>;
struct Topology {
  Groups pointerCycles, ownershipCycles;
  std::map<std::string, std::vector<Edge>> repeatedSharedLinks;
};
struct Lifetime {
  Nodes alive, reachable, retained, survivors;
  Nodes expiredWeak, possibleStorageRetention;
  Groups cycles;
};
bool owning(Relation relation);
Topology topology(const std::vector<Edge> &edges);
Lifetime evaluate(const Snapshot &snapshot);
} // namespace lifegraph::graph
