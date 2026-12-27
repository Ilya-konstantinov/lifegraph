#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// Only a direct two-thread launch with both
// joins after both constructions. No assumptions about the workers' bodies.
namespace spawn {
bool threadClass(CXCursor c) {
  if (c.kind != CXCursor_ClassDecl || name(c) != "thread" ||
      !clang_Location_isInSystemHeader(clang_getCursorLocation(c)))
    return false;
  auto ns = clang_getCursorSemanticParent(c);
  while (ns.kind == CXCursor_Namespace && clang_Cursor_isInlineNamespace(ns))
    ns = clang_getCursorSemanticParent(ns);
  return ns.kind == CXCursor_Namespace && qualified(ns) == "std";
}

bool threadVariable(CXCursor v) {
  if (v.kind != CXCursor_VarDecl)
    return false;
  auto t = clang_getCanonicalType(clang_getCursorType(v));
  return t.kind == CXType_Record && threadClass(clang_getTypeDeclaration(t));
}

bool signature(CXCursor fn) {
  return fn.kind == CXCursor_FunctionDecl && !id(fn).empty() &&
         clang_Cursor_isNull(clang_getSpecializedCursorTemplate(fn)) &&
         clang_getCursorResultType(fn).kind == CXType_Void &&
         !clang_Cursor_isVariadic(fn) && clang_Cursor_getNumArguments(fn) == 1;
}

// Clang may wrap the constructor and &worker in temporary expressions.
string worker(CXCursor stmt, CXCursor state, CXCursor &var) {
  auto vars = children(stmt);
  if (stmt.kind != CXCursor_DeclStmt || vars.size() != 1 ||
      !threadVariable(vars[0]) ||
      clang_Cursor_hasVarDeclGlobalStorage(vars[0]) != 0)
    return {};
  var = vars.front();
  auto ctor = clang_getNullCursor();
  bool direct = false;
  for (auto part : children(var)) {
    if (part.kind == CXCursor_NamespaceRef)
      continue;
    if (part.kind == CXCursor_TypeRef &&
        threadClass(clang_getCursorReferenced(part))) {
      direct = true;
      continue;
    }
    if (!clang_Cursor_isNull(ctor))
      return {};
    ctor = ctors::unwrap(part);
  }
  auto decl = clang_getCursorReferenced(ctor);
  if (!direct || ctor.kind != CXCursor_CallExpr ||
      decl.kind != CXCursor_Constructor ||
      !threadClass(clang_getCursorSemanticParent(decl)) ||
      clang_Cursor_getNumArguments(ctor) != 2 || children(ctor).size() != 2)
    return {};
  auto arg = ctors::unwrap(clang_Cursor_getArgument(ctor, 1));
  if (arg.kind != CXCursor_DeclRefExpr ||
      !clang_equalCursors(clang_getCursorReferenced(arg), state))
    return {};
  auto ref = ctors::unwrap(clang_Cursor_getArgument(ctor, 0));
  if (ref.kind == CXCursor_UnaryOperator) {
    auto operands = children(ref);
    if (clang_getCursorUnaryOperatorKind(ref) != CXUnaryOperator_AddrOf ||
        operands.size() != 1)
      return {};
    ref = ctors::unwrap(operands.front());
  }
  auto target = clang_getCursorReferenced(ref);
  if (ref.kind != CXCursor_DeclRefExpr || !signature(target))
    return {};
  auto param = clang_Cursor_getArgument(target, 0);
  if (!clang_equalTypes(clang_getCanonicalType(clang_getCursorType(param)),
                        clang_getCanonicalType(clang_getCursorType(state))))
    return {};
  return id(target);
}

CXCursor joined(CXCursor call) {
  auto method = clang_getCursorReferenced(call);
  auto xs = children(call);
  if (call.kind != CXCursor_CallExpr || method.kind != CXCursor_CXXMethod ||
      name(method) != "join" ||
      !threadClass(clang_getCursorSemanticParent(method)) ||
      clang_Cursor_getNumArguments(call) != 0 || xs.size() != 1 ||
      xs.front().kind != CXCursor_MemberRefExpr)
    return clang_getNullCursor();
  auto base = children(xs.front());
  if (base.size() != 1 || base.front().kind != CXCursor_DeclRefExpr)
    return clang_getNullCursor();
  return clang_getCursorReferenced(base.front());
}
} // namespace spawn

string spawnFacts(CXCursor fn) {
  bool found = false;
  walk(fn, [&](CXCursor x) {
    if (!found && spawn::threadVariable(x))
      found = true;
  });
  if (!found)
    return "null";
  auto error = [] {
    return obj({{"error", q("expected void launch(State*) with two direct "
                            "std::thread workers followed by one join each")}});
  };
  auto parts = children(fn);
  if (!spawn::signature(fn) || parts.size() != 2 ||
      parts[0].kind != CXCursor_ParmDecl ||
      parts[1].kind != CXCursor_CompoundStmt)
    return error();
  auto state = parts.front();
  auto t = clang_getCanonicalType(clang_getCursorType(state));
  if (t.kind != CXType_Pointer ||
      clang_getPointeeType(t).kind != CXType_Record ||
      clang_isVolatileQualifiedType(t))
    return error();
  for (auto part : children(state))
    if (part.kind != CXCursor_TypeRef && part.kind != CXCursor_NamespaceRef)
      return error();
  auto stmts = children(parts.back());
  if (stmts.size() != 4)
    return error();
  CXCursor a{}, b{};
  auto first = spawn::worker(stmts[0], state, a);
  auto second = spawn::worker(stmts[1], state, b);
  if (first.empty() || second.empty() || clang_equalCursors(a, b))
    return error();
  auto x = spawn::joined(stmts[2]), y = spawn::joined(stmts[3]);
  if (!((clang_equalCursors(a, x) && clang_equalCursors(b, y)) ||
        (clang_equalCursors(a, y) && clang_equalCursors(b, x))))
    return error();
  return obj({{"workers", arr({q(first), q(second)})}});
}

} // namespace lifegraph::project
