#pragma once
#include "lifegraph/frontend/clang.hpp"
#include <initializer_list>
#include <utility>

namespace lifegraph::project {
using Rows = std::vector<std::string>;
std::string q(const std::string &s);
std::string
obj(std::initializer_list<std::pair<std::string, std::string>> pairs);
std::string arr(const Rows &rows);
std::string loc(CXCursor x);
bool external(CXCursor c);
std::string functionId(CXCursor fn);

} // namespace lifegraph::project
