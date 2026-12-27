#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// Two-level component paths identify storage in this root. These facts
// describe assignments only; lifetime and uniqueness are checked separately.
namespace promotion {
using ctors::unwrap;

string slot(CXCursor expr, CXCursor root, CXType &type) {
  expr = unwrap(expr);
  auto sub = clang_getCursorReferenced(expr);
  auto xs = children(expr);
  if (expr.kind != CXCursor_MemberRefExpr || sub.kind != CXCursor_FieldDecl ||
      xs.size() != 1 || id(sub).empty())
    return {};
  auto base = unwrap(xs.front());
  auto receiver = clang_getCursorReferenced(base);
  if (base.kind != CXCursor_MemberRefExpr ||
      receiver.kind != CXCursor_FieldDecl || id(receiver).empty() ||
      id(clang_getCursorSemanticParent(receiver)) != id(root))
    return {};
  auto origin = children(base);
  if (!origin.empty() &&
      (origin.size() != 1 || origin[0].kind != CXCursor_CXXThisExpr))
    return {};
  auto outer = clang_getCanonicalType(clang_getCursorType(receiver));
  if (outer.kind != CXType_Record || field(receiver).mode != "value" ||
      id(clang_getTypeDeclaration(outer)) !=
          id(clang_getCursorSemanticParent(sub)))
    return {};
  type = clang_getCanonicalType(clang_getCursorType(sub));
  if (wrapperMode(type) != "shared_ptr" ||
      !systemDecl(clang_getTypeDeclaration(type)))
    return {};
  return arr({q(id(receiver)), q(id(sub))});
}

bool fresh(CXCursor rhs, CXType type) {
  auto target = clang_getCursorReferenced(rhs);
  return rhs.kind == CXCursor_CallExpr &&
         target.kind == CXCursor_FunctionDecl &&
         name(target) == "make_shared" &&
         qualified(target).starts_with("std::") && systemDecl(target) &&
         clang_Cursor_getNumArguments(rhs) == 0 &&
         clang_equalTypes(type,
                          clang_getCanonicalType(clang_getCursorType(rhs)));
}
} // namespace promotion

string promotionFacts(CXCursor fn) {
  if (fn.kind != CXCursor_Constructor ||
      clang_Cursor_getNumArguments(fn) != 0 || clang_Cursor_isVariadic(fn))
    return "null";
  auto root = clang_getCursorSemanticParent(fn);
  if (id(root).empty())
    return "null";
  auto body = clang_getNullCursor();
  for (auto c : children(fn)) {
    if (c.kind == CXCursor_TypeRef || c.kind == CXCursor_NamespaceRef)
      continue;
    if (c.kind != CXCursor_CompoundStmt || !clang_Cursor_isNull(body))
      return "null";
    body = c;
  }
  if (clang_Cursor_isNull(body))
    return "null";
  Rows facts;
  for (auto stmt : children(body)) {
    auto call = ctors::unwrap(stmt);
    auto op = clang_getCursorReferenced(call);
    if (call.kind != CXCursor_CallExpr || op.kind != CXCursor_CXXMethod ||
        name(op) != "operator=" || !systemDecl(op) ||
        clang_Cursor_getNumArguments(call) != 2)
      return "null";
    CXType left{}, right{};
    auto dst = promotion::slot(clang_Cursor_getArgument(call, 0), root, left);
    if (dst.empty())
      return "null";
    auto rhs = ctors::unwrap(clang_Cursor_getArgument(call, 1));
    string src = "null";
    if (!promotion::fresh(rhs, left)) {
      src = promotion::slot(rhs, root, right);
      if (src.empty() || !clang_equalTypes(left, right))
        return "null";
    }
    facts.push_back(
        obj({{"dst", dst}, {"src", src}, {"location", q(loc(call))}}));
  }
  return facts.empty() ? "null" : arr(facts);
}

} // namespace lifegraph::project
