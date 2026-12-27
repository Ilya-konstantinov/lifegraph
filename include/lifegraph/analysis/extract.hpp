#pragma once
#include "lifegraph/frontend/clang.hpp"
#include <iosfwd>

namespace lifegraph::proof {
void trace(CXCursor root, CXCursor fn, const std::string &candidate,
           std::ostream &out);
int extract(CXCursor scope, CXCursor root, std::string wanted,
            std::string candidate);
} // namespace lifegraph::proof
