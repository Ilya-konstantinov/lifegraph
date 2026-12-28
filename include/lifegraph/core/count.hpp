#pragma once
#include "lifegraph/core/ir.hpp"

namespace lifegraph::core {
// Explicit intrusive count contracts have one abstract resource. They
// project only operations covered by the caller's effect preconditions.
struct CountEvent {
  std::string kind;        // acquire, release, use, or unknown
  std::string location;    // absolute path:line:column
  std::string reason = {}; // explanation for an unknown event
  bool operator==(const CountEvent &) const = default;
};
struct CountBlock {
  std::vector<CountEvent> events;
  std::vector<BlockId> successors;
  bool operator==(const CountBlock &) const = default;
};
struct CountModel {
  std::string id, name, location, resource,
      mode;           // mode: isolated, protected, stable_copy
  unsigned holds = 0; // 0/1 initial independent owners, protected requires 1
  BlockId entry = 0;
  std::map<BlockId, CountBlock> blocks;
  std::string reason; // nonempty means unsupported
  bool operator==(const CountModel &) const = default;
};
struct CountSite {
  std::string function, name, resource, kind, location, callee;
  auto operator<=>(const CountSite &) const = default;
};
struct CountFacts {
  std::set<CountSite> sites;
  std::vector<CountModel> models;
};
} // namespace lifegraph::core
