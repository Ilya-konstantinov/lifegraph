#include "lifegraph/frontend/fields.hpp"
#include <cstdlib>
#include <sstream>

namespace lifegraph {
using namespace std;
static set<string> contracts(const char *key) {
  set<string> names;
  if (auto env = getenv(key)) {
    istringstream input(env);
    for (string item; getline(input, item, ',');)
      names.insert(item);
  }
  return names;
}
const auto sharedTypes = contracts("LIFEGRAPH_SHARED_TYPE");
const set<string> sharedFields = contracts("LIFEGRAPH_SHARED_FIELD");
bool isShared(const string &mode) {
  return mode == "shared_ptr" || mode == "shared";
}
// Resolve the canonical template, including through typedefs. No inference
// from method names or implementation details.
string wrapperMode(CXType t) {
  auto decl = clang_getTypeDeclaration(t);
  auto n = name(decl);
  if ((n == "shared_ptr" || n == "weak_ptr" || n == "unique_ptr") &&
      qualified(decl).starts_with("std::"))
    return n;
  if (!sharedTypes.empty() && sharedTypes.contains(qualified(decl)) &&
      clang_Type_getTemplateArgumentAsType(t, 0).kind != CXType_Invalid)
    return "shared";
  return {};
}
Field field(CXCursor c) {
  auto t = clang_getCanonicalType(clang_getCursorType(c));
  string mode = wrapperMode(t);
  if (!mode.empty()) {
    t = clang_Type_getTemplateArgumentAsType(t, 0);
  } else if (t.kind == CXType_Pointer || t.kind == CXType_LValueReference ||
             t.kind == CXType_RValueReference) {
    mode = t.kind == CXType_Pointer && !sharedFields.empty() &&
                   sharedFields.contains(qualified(c))
               ? "shared"
               : "raw/ref";
    t = clang_getPointeeType(t);
  }
  if (mode.empty())
    mode = "value";
  auto d = clang_getTypeDeclaration(t);
  return {c, clang_getCursorDefinition(d), id(d), mode,
          str(clang_getTypeSpelling(t))};
}
vector<Field> fields(CXCursor c) {
  vector<Field> fs;
  for (auto f : children(c))
    if (f.kind == CXCursor_FieldDecl)
      fs.push_back(field(f));
  return fs;
}

} // namespace lifegraph
