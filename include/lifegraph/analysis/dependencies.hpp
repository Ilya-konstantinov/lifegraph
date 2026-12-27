#pragma once
#include "lifegraph/analysis/constructors.hpp"

namespace lifegraph {
struct Edge {
  std::string from, to, reason;
  bool shared;
  std::string detach = {};
};
void constructorEdges(CXCursor ctor, const std::vector<Field> &fs,
                      std::vector<Edge> &edges);
int analyze(CXCursor root, std::string dot, const ctors::Index &index);
} // namespace lifegraph
