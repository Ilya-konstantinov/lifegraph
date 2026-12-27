#pragma once
#include <clang-c/Index.h>
#include <functional>
#include <string>
#include <vector>

namespace lifegraph {
std::string str(CXString s);
std::string name(CXCursor c);
std::string id(CXCursor c);
std::string where(CXCursor c);
std::vector<CXCursor> children(CXCursor c);
std::vector<CXCursor> descendants(CXCursor c);
std::string qualified(CXCursor c);
void roots(CXCursor scope, const std::string &target,
           std::vector<CXCursor> &found);
void walk(CXCursor c, const std::function<void(CXCursor)> &visit);
bool identifier(const std::string &s);
bool systemDecl(CXCursor x);
bool typePart(CXCursor c);
std::vector<std::string> tokens(CXCursor c);
std::string memberPath(CXCursor x, CXCursor root);

} // namespace lifegraph
