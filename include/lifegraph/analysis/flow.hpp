#pragma once
#include "lifegraph/analysis/constructors.hpp"

namespace lifegraph::flow {
struct Unsupported {
  std::string why;
};
[[noreturn]] void stop(CXCursor x, std::string why);
void lookup(CXCursor scope, const std::string &wanted,
            std::vector<CXCursor> &found);
int analyze(CXCursor scope, CXCursor root, const ctors::Index &index,
            std::string wanted);
} // namespace lifegraph::flow
