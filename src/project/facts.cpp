#include "lifegraph/project/facts.hpp"

namespace lifegraph::project {
using namespace std;
string q(const string &s) {
  string r = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\')
      r += '\\';
    if (c < 32) {
      static const char hex[] = "0123456789abcdef";
      r += "\\u00";
      r += hex[c >> 4];
      r += hex[c & 15];
    } else
      r += c;
  }
  return r + '"';
}
string obj(initializer_list<pair<string, string>> pairs) {
  string out = "{";
  for (auto &[key, v] : pairs) {
    if (out.size() > 1)
      out += ',';
    out += q(key) + ":" + v;
  }
  return out + "}";
}
string arr(const Rows &rows) {
  string out = "[";
  for (auto &v : rows) {
    if (out.size() > 1)
      out += ',';
    out += v;
  }
  return out + "]";
}
string loc(CXCursor x) {
  CXFile file{};
  unsigned line = 0;
  clang_getExpansionLocation(clang_getCursorLocation(x), &file, &line, nullptr,
                             nullptr);
  return str(clang_File_tryGetRealPathName(file)) + ":" + to_string(line);
}
bool external(CXCursor c) {
  return clang_Cursor_isNull(c) ||
         clang_Location_isInSystemHeader(clang_getCursorLocation(c));
}
// libclang may issue the same USR for different dependent signatures
// (e.g. decltype(t.a) vs decltype(t.b)). Identify a template definition
// by its physical expansion site too. Keep explicit specializations separate:
// their bodies do not share the template's definition location.
string functionId(CXCursor fn) {
  CXCursor pattern = fn;
  if (fn.kind != CXCursor_FunctionTemplate) {
    if (fn.kind != CXCursor_FunctionDecl && fn.kind != CXCursor_CXXMethod)
      return id(fn);
    pattern = clang_getSpecializedCursorTemplate(fn);
    if (pattern.kind != CXCursor_FunctionTemplate)
      return id(fn);
  }
  auto definition = clang_isCursorDefinition(pattern)
                        ? pattern
                        : clang_getCursorDefinition(pattern);
  if (definition.kind != CXCursor_FunctionTemplate)
    return id(fn);
  auto site = clang_getCursorLocation(definition);
  if (fn.kind != CXCursor_FunctionTemplate) {
    auto body = clang_getCursorDefinition(fn);
    if (clang_Cursor_isNull(body) ||
        !clang_equalLocations(site, clang_getCursorLocation(body)))
      return id(fn);
  }
  CXFile file{};
  unsigned offset = 0;
  clang_getExpansionLocation(site, &file, nullptr, nullptr, &offset);
  if (!file)
    return id(fn);
  auto path = str(clang_File_tryGetRealPathName(file));
  if (path.empty())
    return id(fn);
  return id(definition) + "@definition:" + path + ":" + to_string(offset);
}

} // namespace lifegraph::project
