#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/expressions.hpp"
#include "lifegraph/project/facts.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// Project the lifetime of a single local handle out of a larger function.
// Unsupported code independent of that handle is irrelevant to its last use.
// The enclosing declaration block, not the whole function, is one lifetime.
namespace owner_flow {
bool same(CXCursor a, CXCursor b) { return clang_equalCursors(a, b); }
bool reference(CXCursor x, CXCursor v) {
  return (x.kind == CXCursor_DeclRefExpr || x.kind == CXCursor_VariableRef) &&
         same(clang_getCursorReferenced(x), v);
}
bool arrow(CXCursor call, CXCursor v) {
  auto method = clang_getCursorReferenced(call);
  return call.kind == CXCursor_CallExpr && systemDecl(method) &&
         (name(method) == "operator->" || name(method) == "operator*") &&
         clang_Cursor_getNumArguments(call) == 1 &&
         reference(ctors::unwrap(clang_Cursor_getArgument(call, 0)), v);
}
// A reference parameter is transparent only if its visible implementation
// uses the handle exclusively to access its pointee.
bool observes(CXCursor call, CXCursor v) {
  if (call.kind != CXCursor_CallExpr ||
      clang_Cursor_getNumArguments(call) != 1 ||
      !reference(ctors::unwrap(clang_Cursor_getArgument(call, 0)), v))
    return false;
  auto method = clang_getCursorReferenced(call);
  if (external(method) ||
      (method.kind != CXCursor_FunctionDecl &&
       method.kind != CXCursor_CXXMethod) ||
      (method.kind == CXCursor_CXXMethod && clang_CXXMethod_isVirtual(method)))
    return false;
  auto fn = clang_getCursorDefinition(method);
  if (clang_Cursor_getNumArguments(fn) != 1)
    return false;
  auto p = clang_Cursor_getArgument(fn, 0);
  auto t = clang_getCanonicalType(clang_getCursorType(p));
  if (t.kind != CXType_LValueReference ||
      memory_ir::mode(clang_getPointeeType(t)) != "shared")
    return false;
  int refs = 0, reads = 0;
  bool capture = false;
  walk(fn, [&](CXCursor x) {
    if (x.kind == CXCursor_LambdaExpr)
      capture = true;
    if (reference(x, p))
      ++refs;
    if (arrow(x, p))
      ++reads;
  });
  return !capture && refs > 0 && refs == reads;
}
struct Projection {
  CXCursor var, site;
  Rows events;
  string reason;
  bool found = false;
  void event(string op, CXCursor x) {
    events.push_back(obj({{"op", q(op)}, {"location", q(loc(x))}}));
  }
  bool contains(CXCursor x) const {
    bool seen = false;
    walk(x, [&](CXCursor n) {
      if (reference(n, var))
        seen = true;
    });
    return seen;
  }
  bool readOnlyLoop(CXCursor x) const {
    int refs = 0, reads = 0;
    bool captured = false;
    walk(x, [&](CXCursor n) {
      if (n.kind == CXCursor_LambdaExpr)
        captured = true;
      if (reference(n, var))
        ++refs;
      if (arrow(n, var))
        ++reads;
    });
    return !captured && refs > 0 && refs == reads;
  }
  void visit(CXCursor x, bool statement) {
    if (same(x, site)) {
      found = true;
      event(statement ? "append" : "opaque", x);
      return;
    }
    if (x.kind == CXCursor_CompoundStmt) {
      for (auto c : children(x))
        visit(c, true);
      return;
    }
    if (x.kind == CXCursor_UnexposedExpr || x.kind == CXCursor_ParenExpr) {
      auto xs = children(x);
      for (auto c : xs)
        visit(c, statement && xs.size() == 1);
      return;
    }
    if (x.kind == CXCursor_IfStmt) {
      auto xs = children(x);
      if ((xs.size() != 2 && xs.size() != 3) ||
          !clang_isExpression(xs[0].kind)) {
        if (contains(x))
          event("opaque", x);
        return;
      }
      visit(xs[0], false);
      event("branch", x);
      visit(xs[1], true);
      event("else", x);
      if (xs.size() == 3)
        visit(xs[2], true);
      event("join", x);
      return;
    }
    if ((x.kind == CXCursor_ForStmt || x.kind == CXCursor_CXXForRangeStmt ||
         x.kind == CXCursor_DoStmt || x.kind == CXCursor_WhileStmt) &&
        readOnlyLoop(x)) {
      event("read", x);
      return;
    }
    if (x.kind == CXCursor_ForStmt || x.kind == CXCursor_CXXForRangeStmt ||
        x.kind == CXCursor_DoStmt || x.kind == CXCursor_WhileStmt ||
        x.kind == CXCursor_SwitchStmt || x.kind == CXCursor_CXXTryStmt ||
        x.kind == CXCursor_LambdaExpr ||
        x.kind == CXCursor_ConditionalOperator) {
      if (contains(x))
        event("opaque", x);
      return;
    }
    if (arrow(x, var) || observes(x, var)) {
      event("read", x);
      return;
    }
    if (reference(x, var)) {
      event("opaque", x);
      return;
    }
    for (auto c : children(x))
      visit(c, false);
    if (statement &&
        (x.kind == CXCursor_ReturnStmt || x.kind == CXCursor_CXXThrowExpr))
      event("exit", x);
  }
  string extract(CXCursor fn) {
    auto t = clang_getCanonicalType(clang_getCursorType(var));
    if (clang_isConstQualifiedType(t) || clang_isVolatileQualifiedType(t))
      reason = "const/volatile";
    auto block = clang_getNullCursor();
    walk(fn, [&](CXCursor x) {
      if (x.kind == CXCursor_GotoStmt || x.kind == CXCursor_IndirectGotoStmt ||
          x.kind == CXCursor_GCCAsmStmt || x.kind == CXCursor_MSAsmStmt)
        reason = "unstructured control flow";
      if (x.kind != CXCursor_CompoundStmt)
        return;
      for (auto stmt : children(x))
        if (stmt.kind == CXCursor_DeclStmt)
          for (auto v : children(stmt))
            if (same(v, var))
              block = x;
    });
    if (!clang_Cursor_isNull(block)) {
      visit(block, true);
      event("end", block);
    }
    if (!found)
      reason =
          "could not establish a single insertion in the local owner's scope";
    return obj({{"declaration", q(loc(var))},
                {"events", arr(events)},
                {"issue", q(reason)}});
  }
};
string projectOwner(CXCursor var, CXCursor site, CXCursor fn) {
  return Projection{var, site, {}, {}}.extract(fn);
}
} // namespace owner_flow

} // namespace lifegraph::project
