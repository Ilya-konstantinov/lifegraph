#include "lifegraph/frontend/clang.hpp"
#include <utility>

namespace lifegraph {
using namespace std;
string str(CXString s) {
  auto value = clang_getCString(s);
  string out = value ? value : "";
  clang_disposeString(s);
  return out;
}
string name(CXCursor c) { return str(clang_getCursorSpelling(c)); }
string id(CXCursor c) { return str(clang_getCursorUSR(c)); }
string where(CXCursor c) {
  CXFile file{};
  unsigned line{};
  clang_getExpansionLocation(clang_getCursorLocation(c), &file, &line, nullptr,
                             nullptr);
  return str(clang_getFileName(file)) + ":" + to_string(line);
}
static vector<CXCursor> collectChildren(CXCursor c, bool deep) {
  struct Result {
    std::vector<CXCursor> nodes;
    bool deep;
  } r{{}, deep};
  clang_visitChildren(
      c,
      [](CXCursor item, CXCursor, CXClientData data) {
        auto &out = *static_cast<Result *>(data);
        out.nodes.push_back(item);
        return out.deep ? CXChildVisit_Recurse : CXChildVisit_Continue;
      },
      &r);
  return std::move(r.nodes);
}

vector<CXCursor> children(CXCursor c) { return collectChildren(c, false); }
vector<CXCursor> descendants(CXCursor c) { return collectChildren(c, true); }
string qualified(CXCursor c) {
  string s = name(c);
  for (auto p = clang_getCursorSemanticParent(c);
       !clang_Cursor_isNull(p) && p.kind != CXCursor_TranslationUnit;
       p = clang_getCursorSemanticParent(p))
    if (!name(p).empty())
      s = name(p) + "::" + s;
  return s;
}
void roots(CXCursor scope, const string &target, vector<CXCursor> &found) {
  for (auto c : children(scope)) {
    if (clang_Location_isInSystemHeader(clang_getCursorLocation(c)))
      continue;
    bool record = c.kind == CXCursor_StructDecl || c.kind == CXCursor_ClassDecl;
    if (record && clang_isCursorDefinition(c) && qualified(c) == target)
      found.push_back(c);
    if (record || c.kind == CXCursor_Namespace ||
        c.kind == CXCursor_LinkageSpec)
      roots(c, target, found);
  }
}
void walk(CXCursor c, const function<void(CXCursor)> &visit) {
  visit(c);
  for (auto x : children(c))
    walk(x, visit);
}
bool identifier(const string &s) {
  return !s.empty() && !(s.front() >= '0' && s.front() <= '9') &&
         s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvw"
                             "xyz0123456789_") == string::npos;
}
bool systemDecl(CXCursor x) {
  return clang_Location_isInSystemHeader(clang_getCursorLocation(x));
}
bool typePart(CXCursor c) {
  return c.kind == CXCursor_TypeRef || c.kind == CXCursor_NamespaceRef;
}

// The delete[] form is indistinguishable from delete by cursor kinds alone.
vector<string> tokens(CXCursor c) {
  auto tu = clang_Cursor_getTranslationUnit(c);
  CXToken *data = nullptr;
  unsigned count = 0;
  clang_tokenize(tu, clang_getCursorExtent(c), &data, &count);
  vector<string> result;
  for (unsigned i = 0; i < count; ++i)
    if (clang_getTokenKind(data[i]) != CXToken_Comment)
      result.push_back(str(clang_getTokenSpelling(tu, data[i])));
  clang_disposeTokens(tu, data, count);
  return result;
}

string memberPath(CXCursor x, CXCursor root) {
  while (x.kind == CXCursor_UnexposedExpr || x.kind == CXCursor_ParenExpr) {
    auto inner = children(x);
    if (inner.size() != 1)
      return {};
    x = inner.front();
  }
  if (x.kind != CXCursor_MemberRefExpr)
    return {};
  auto ref = clang_getCursorReferenced(x);
  if (ref.kind != CXCursor_FieldDecl)
    return {};
  auto base = children(x);
  if (base.empty() ||
      (base.size() == 1 && base.front().kind == CXCursor_CXXThisExpr))
    return id(clang_getCursorSemanticParent(ref)) == id(root) ? name(ref) : "";
  if (base.size() != 1)
    return {};
  auto parent = memberPath(base.front(), root);
  return parent.empty() ? "" : parent + "." + name(ref);
}

} // namespace lifegraph
