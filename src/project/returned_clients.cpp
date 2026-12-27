#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <map>

namespace lifegraph::project {
using namespace std;
// Record how callers consume by-value
// records. No conclusion about a callee's return paths is made here.
namespace returned_clients {
struct Client {
  string callee, location;
  string kind = "unknown", variable;
  Rows uses;
};

struct Extractor {
  vector<CXCursor> path;
  vector<Client> calls;
  map<string, size_t> locals;

  // Walk only through transparent expression wrappers, never a conversion,
  // constructor, conditional or another statement.
  CXCursor parent(size_t &n) const {
    while (n) {
      auto x = path[--n];
      if ((x.kind != CXCursor_UnexposedExpr && x.kind != CXCursor_ParenExpr) ||
          children(x).size() != 1)
        return x;
    }
    return clang_getNullCursor();
  }

  void member(Client &client, CXCursor expr, size_t depth) const {
    auto fieldDecl = clang_getCursorReferenced(expr);
    if (expr.kind != CXCursor_MemberRefExpr ||
        fieldDecl.kind != CXCursor_FieldDecl || id(fieldDecl).empty()) {
      client.kind = "unknown";
      return;
    }
    string kind = "unknown";
    auto context = parent(depth);
    if (context.kind == CXCursor_MemberRefExpr) {
      auto method = clang_getCursorReferenced(context);
      auto call = parent(depth);
      if (call.kind == CXCursor_CallExpr &&
          clang_equalCursors(method, clang_getCursorReferenced(call)) &&
          method.kind == CXCursor_CXXMethod &&
          clang_CXXMethod_isConst(method) && systemDecl(method) &&
          name(method) == "empty" && clang_Cursor_getNumArguments(call) == 0)
        kind = "observe";
    } else if (context.kind == CXCursor_CallExpr) {
      auto target = clang_getCursorReferenced(context);
      if (name(target) == "move" && systemDecl(target) &&
          qualified(target).starts_with("std::") &&
          clang_Cursor_getNumArguments(context) == 1) {
        kind = "move";
      } else {
        // A separate string field passed to a function does not copy an
        // owning handle in this aggregate. This is not a noescape summary.
        auto t = clang_getTypeDeclaration(
            clang_getCanonicalType(clang_getCursorType(fieldDecl)));
        if (name(t) == "basic_string" && systemDecl(t) &&
            qualified(t).starts_with("std::") &&
            (target.kind == CXCursor_FunctionDecl ||
             target.kind == CXCursor_CXXMethod))
          kind = "observe";
      }
    }
    client.uses.push_back(obj({{"field", q(id(fieldDecl))},
                               {"location", q(loc(expr))},
                               {"kind", q(kind)}}));
  }

  void call(CXCursor x) {
    auto target = clang_getCursorReferenced(x);
    if (external(target) || (target.kind != CXCursor_FunctionDecl &&
                             target.kind != CXCursor_CXXMethod &&
                             target.kind != CXCursor_FunctionTemplate))
      return;
    auto type = clang_getCanonicalType(clang_getCursorResultType(target));
    if (type.kind != CXType_Record || id(target).empty())
      return;

    Client client;
    client.callee = functionId(target);
    client.location = loc(x);
    size_t n = path.size();
    auto p = parent(n);
    if (p.kind == CXCursor_VarDecl &&
        clang_Cursor_hasVarDeclGlobalStorage(p) == 0 &&
        clang_getCanonicalType(clang_getCursorType(p)).kind == CXType_Record &&
        clang_equalCursors(ctors::unwrap(clang_Cursor_getVarDeclInitializer(p)),
                           x) &&
        !id(p).empty()) {
      client.kind = "local";
      client.variable = name(p);
      locals.emplace(id(p), calls.size());
    } else if (p.kind == CXCursor_MemberRefExpr) {
      client.kind = "temporary";
      member(client, p, n);
    }
    calls.push_back(std::move(client));
  }

  void visit(CXCursor x, bool captured = false) {
    if (x.kind == CXCursor_CallExpr)
      call(x);
    if (x.kind == CXCursor_DeclRefExpr && !locals.empty()) {
      auto found = locals.find(id(clang_getCursorReferenced(x)));
      if (found != locals.end()) {
        auto &client = calls[found->second];
        size_t n = path.size();
        auto expr = parent(n);
        if (captured)
          client.kind = "unknown";
        else
          member(client, expr, n);
      }
    }
    path.push_back(x);
    for (auto part : children(x))
      visit(part, captured || x.kind == CXCursor_LambdaExpr);
    path.pop_back();
  }
};
} // namespace returned_clients

string returnedClients(CXCursor fn) {
  returned_clients::Extractor extractor;
  extractor.visit(fn);
  Rows rows;
  for (auto &client : extractor.calls)
    rows.push_back(obj({{"callee", q(client.callee)},
                        {"location", q(client.location)},
                        {"kind", q(client.kind)},
                        {"name", q(client.variable)},
                        {"uses", arr(client.uses)}}));
  return arr(rows);
}

} // namespace lifegraph::project
