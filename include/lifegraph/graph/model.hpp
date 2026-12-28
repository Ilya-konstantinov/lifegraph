#pragma once
#include <string>
#include <vector>

namespace lifegraph::graph {
enum class Relation { Shared, Unique, Borrow, Weak };
struct Edge {
  std::string source, target, label, location;
  Relation relation;
  bool container = false;
  bool operator==(const Edge &) const = default;
};
struct Type {
  std::string id, name, location;
  std::vector<Edge> edges;
  bool operator==(const Type &) const = default;
};
struct Snapshot {
  std::string function, location;
  std::vector<std::string> objects;
  std::vector<Edge> edges;
  std::vector<std::string> owners, roots;
  bool explicitRoots = false;
  std::vector<std::string> weakObservers, makeShared;
  bool operator==(const Snapshot &) const = default;
};
struct Facts {
  std::vector<Type> types;
  std::vector<Snapshot> snapshots;
};
} // namespace lifegraph::graph
