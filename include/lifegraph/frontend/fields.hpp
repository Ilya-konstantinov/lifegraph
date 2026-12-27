#pragma once
#include "lifegraph/frontend/clang.hpp"
#include <set>

namespace lifegraph {
struct Field {
  CXCursor cursor, record;
  std::string key, mode, type;
};
extern const std::set<std::string> sharedFields;
bool isShared(const std::string &mode);
std::string wrapperMode(CXType t);
Field field(CXCursor c);
std::vector<Field> fields(CXCursor c);

} // namespace lifegraph
