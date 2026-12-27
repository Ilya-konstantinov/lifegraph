#pragma once
#include "lifegraph/frontend/clang.hpp"

namespace lifegraph::project {
bool isMove(CXCursor x);
CXCursor stripConstructor(CXCursor x);
bool sharedFactory(CXCursor x);
namespace memory_ir {
std::string mode(CXType type);
}
namespace owner_flow {
std::string projectOwner(CXCursor var, CXCursor site, CXCursor fn);
}
} // namespace lifegraph::project
