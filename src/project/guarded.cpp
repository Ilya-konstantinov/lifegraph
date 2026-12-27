#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// A syntactic, scoped borrow. The contract, not AST shape, must establish
// protection against writers and absence of effects in the interior.
namespace guarded {
CXCursor init(CXCursor stmt, CXCursor &var) {
  auto xs = children(stmt);
  if (stmt.kind != CXCursor_DeclStmt || xs.size() != 1 ||
      xs[0].kind != CXCursor_VarDecl ||
      clang_Cursor_hasVarDeclGlobalStorage(xs[0]) != 0)
    return clang_getNullCursor();
  var = xs[0];
  auto result = clang_getNullCursor();
  for (auto c : children(var)) {
    if (c.kind == CXCursor_TypeRef || c.kind == CXCursor_NamespaceRef)
      continue;
    if (c.kind != CXCursor_CallExpr || !clang_Cursor_isNull(result))
      return clang_getNullCursor();
    result = c;
  }
  return result;
}
CXCursor fieldOfThis(CXCursor x) {
  x = ctors::unwrap(x);
  auto xs = children(x);
  auto f = clang_getCursorReferenced(x);
  if (x.kind == CXCursor_MemberRefExpr && f.kind == CXCursor_FieldDecl &&
      (xs.empty() || (xs.size() == 1 && xs[0].kind == CXCursor_CXXThisExpr)))
    return f;
  return clang_getNullCursor();
}
CXCursor base(CXCursor call) {
  auto xs = children(call);
  auto decl = clang_getCursorReferenced(call);
  if (call.kind != CXCursor_CallExpr || xs.size() != 1 ||
      xs[0].kind != CXCursor_MemberRefExpr || decl.kind != CXCursor_CXXMethod ||
      clang_CXXMethod_isStatic(decl) || clang_CXXMethod_isVirtual(decl) ||
      clang_Cursor_getNumArguments(decl) != 0)
    return clang_getNullCursor();
  auto ys = children(xs[0]);
  return ys.size() == 1 ? ctors::unwrap(ys[0]) : clang_getNullCursor();
}
string extract(CXCursor fn) {
  if (fn.kind != CXCursor_CXXMethod)
    return "null";
  vector<CXCursor> stmts;
  for (auto c : children(fn))
    if (c.kind == CXCursor_CompoundStmt)
      stmts = children(c);
  if (stmts.size() < 4)
    return "null";
  CXCursor guard{}, ptr{};
  auto ctor = init(stmts[0], guard), getter = init(stmts[1], ptr);
  if (clang_getCursorReferenced(ctor).kind != CXCursor_Constructor ||
      clang_getCanonicalType(clang_getCursorType(guard)).kind !=
          CXType_Record ||
      clang_isVolatileQualifiedType(clang_getCursorType(ptr)) ||
      clang_Cursor_getNumArguments(ctor) != 1 ||
      getter.kind != CXCursor_CallExpr ||
      clang_getCanonicalType(clang_getCursorType(ptr)).kind != CXType_Pointer)
    return "null";
  auto addr = ctors::unwrap(clang_Cursor_getArgument(ctor, 0));
  if (addr.kind != CXCursor_UnaryOperator ||
      clang_getCursorUnaryOperatorKind(addr) != CXUnaryOperator_AddrOf ||
      children(addr).size() != 1)
    return "null";
  auto mu = fieldOfThis(children(addr)[0]),
       container = fieldOfThis(base(getter));
  if (clang_Cursor_isNull(mu) || clang_Cursor_isNull(container))
    return "null";
  for (auto c : {stmts[2], stmts.back()}) {
    auto recv = base(c);
    if (recv.kind != CXCursor_DeclRefExpr ||
        !clang_equalCursors(clang_getCursorReferenced(recv), ptr))
      return "null";
  }
  // Reject escapes of the guard, pointer rebinding, unknown control exits
  // and any unmodelled use of the local pointer outside a direct call argument.
  bool ok = true;
  Rows effects;
  int refs = 0, args = 0, containers = 0, receivers = 0;
  for (size_t i = 3; i + 1 < stmts.size(); ++i)
    walk(stmts[i], [&](CXCursor x) {
      auto k = x.kind;
      if (k == CXCursor_ReturnStmt || k == CXCursor_GotoStmt ||
          k == CXCursor_IndirectGotoStmt || k == CXCursor_CXXThrowExpr ||
          k == CXCursor_LambdaExpr || k == CXCursor_CXXTryStmt ||
          k == CXCursor_AsmStmt || k == CXCursor_CXXDeleteExpr ||
          k == CXCursor_CXXNewExpr || k == CXCursor_UnexposedStmt ||
          k == CXCursor_LabelStmt)
        ok = false;
      auto ref = clang_getCursorReferenced(x);
      if (k == CXCursor_DeclRefExpr) {
        if (clang_equalCursors(ref, guard))
          ok = false;
        if (clang_equalCursors(ref, ptr))
          ++refs;
      }
      if (k == CXCursor_MemberRefExpr) {
        if (clang_equalCursors(ref, mu))
          ok = false;
        if (clang_equalCursors(ref, container))
          ++containers;
      }
      if (k == CXCursor_VarDecl) {
        auto type = clang_getCanonicalType(clang_getCursorType(x));
        if (clang_Cursor_hasVarDeclGlobalStorage(x) != 0 ||
            clang_isVolatileQualifiedType(type))
          ok = false;
        if (type.kind == CXType_Record) {
          auto cls = qualified(clang_getTypeDeclaration(type));
          effects.push_back(
              q(cls + "::~" + name(clang_getTypeDeclaration(type))));
        }
      }
      if (k != CXCursor_CallExpr)
        return;
      auto parts = children(x);
      if (ref.kind == CXCursor_CXXMethod && !parts.empty() &&
          parts[0].kind == CXCursor_MemberRefExpr) {
        auto object = children(parts[0]);
        if (object.size() == 1 &&
            clang_equalCursors(fieldOfThis(object[0]), container))
          ++receivers;
      }
      if (id(ref).empty() ||
          (ref.kind == CXCursor_CXXMethod && clang_CXXMethod_isVirtual(ref)))
        ok = false;
      effects.push_back(q(qualified(ref)));
      for (int j = 0; j < clang_Cursor_getNumArguments(x); ++j) {
        auto arg = ctors::unwrap(clang_Cursor_getArgument(x, j));
        if (arg.kind == CXCursor_DeclRefExpr &&
            clang_equalCursors(clang_getCursorReferenced(arg), ptr)) {
          ++args;
          if (j >= clang_Cursor_getNumArguments(ref) ||
              clang_getCanonicalType(
                  clang_getCursorType(clang_Cursor_getArgument(ref, j)))
                      .kind != CXType_Pointer)
            ok = false;
        }
      }
    });
  if (!ok || refs != args || containers != receivers)
    return "null";
  return obj({{"guard", q(qualified(clang_getCursorReferenced(ctor)))},
              {"mutex", q(qualified(mu))},
              {"container", q(qualified(container))},
              {"getter", q(qualified(clang_getCursorReferenced(getter)))},
              {"local", q(id(ptr))},
              {"effects", arr(effects)},
              {"guard_site", q(loc(ctor))},
              {"getter_site", q(loc(getter))}});
}
} // namespace guarded

} // namespace lifegraph::project
