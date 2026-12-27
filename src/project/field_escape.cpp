#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <set>

namespace lifegraph::project {
using namespace std;
// Negative evidence only. A matching occurrence need not escape at runtime;
// the absence of an occurrence does not establish a closed lifetime.
namespace field_escape {
bool tracked(CXCursor x) {
  if (x.kind != CXCursor_MemberRefExpr)
    return false;
  auto decl = clang_getCursorReferenced(x);
  if (decl.kind != CXCursor_FieldDecl || external(decl))
    return false;
  auto type = clang_getCanonicalType(clang_getCursorType(decl));
  return type.kind == CXType_Pointer || !wrapperMode(type).empty();
}

bool ownField(CXCursor x, CXCursor root) {
  x = ctors::unwrap(x);
  auto decl = clang_getCursorReferenced(x);
  if (x.kind != CXCursor_MemberRefExpr || decl.kind != CXCursor_FieldDecl ||
      id(clang_getCursorSemanticParent(decl)) != id(root))
    return false;
  auto base = children(x);
  return base.empty() ||
         (base.size() == 1 && base[0].kind == CXCursor_CXXThisExpr);
}

// Exempt exactly the shape analyzed as a component binding by bindings().
// A constructor that publishes into another object's member is not exempt.
bool binding(CXCursor lhs, CXCursor rhs, CXCursor fn) {
  if (fn.kind != CXCursor_Constructor)
    return false;
  auto root = clang_getCursorSemanticParent(fn);
  if (!ownField(rhs, root) || !tracked(ctors::unwrap(lhs)))
    return false;
  auto parts = children(ctors::unwrap(lhs));
  if (parts.size() != 1)
    return false;
  auto base = ctors::unwrap(parts[0]);
  if (base.kind == CXCursor_CallExpr && name(base) == "operator->" &&
      clang_Cursor_getNumArguments(base) == 1)
    base = clang_Cursor_getArgument(base, 0);
  return ownField(base, root);
}

struct Collector {
  Rows rows;
  set<pair<string, unsigned>> reported;

  void note(CXCursor x, const string &reason) {
    if (!tracked(x))
      return;
    auto usr = id(clang_getCursorReferenced(x));
    unsigned offset = 0;
    clang_getExpansionLocation(clang_getCursorLocation(x), nullptr, nullptr,
                               nullptr, &offset);
    if (!usr.empty() && reported.emplace(usr, offset).second)
      rows.push_back(obj(
          {{"field", q(usr)}, {"location", q(loc(x))}, {"reason", q(reason)}}));
  }

  // Inspect the value at a sink, not all its subexpressions. In particular
  // p->count and p->work() do not in themselves publish p.
  void value(CXCursor x, const string &reason) {
    x = ctors::unwrap(x);
    if (x.kind == CXCursor_MemberRefExpr) {
      note(x, reason);
      return;
    }
    auto xs = children(x);
    if (x.kind == CXCursor_CallExpr) {
      auto target = clang_getCursorReferenced(x);
      if (target.kind == CXCursor_CXXMethod && name(target) == "get" &&
          !xs.empty() && xs[0].kind == CXCursor_MemberRefExpr) {
        auto base = children(xs[0]);
        if (base.size() == 1)
          value(base[0], reason);
      } else if (target.kind == CXCursor_Constructor ||
                 name(target) == "operator->" || name(target) == "operator*" ||
                 qualified(target) == "std::move" ||
                 qualified(target) == "std::forward") {
        for (int i = 0; i < clang_Cursor_getNumArguments(x); ++i)
          value(clang_Cursor_getArgument(x, i), reason);
      }
      return;
    }
    if (x.kind == CXCursor_ConditionalOperator && xs.size() == 3) {
      value(xs[1], reason);
      value(xs[2], reason);
      return;
    }
    if (x.kind == CXCursor_UnaryOperator &&
        clang_getCursorUnaryOperatorKind(x) == CXUnaryOperator_AddrOf)
      return; // visit() records the address sink, even in a variable
              // initializer.
    if (x.kind == CXCursor_UnaryOperator || x.kind == CXCursor_InitListExpr ||
        x.kind == CXCursor_CStyleCastExpr ||
        x.kind == CXCursor_CXXStaticCastExpr ||
        x.kind == CXCursor_CXXReinterpretCastExpr ||
        x.kind == CXCursor_CXXConstCastExpr ||
        x.kind == CXCursor_CXXDynamicCastExpr ||
        x.kind == CXCursor_CXXFunctionalCastExpr)
      for (auto part : xs)
        if (clang_isExpression(part.kind))
          value(part, reason);
  }

  void visit(CXCursor x, CXCursor fn) {
    if (x.kind == CXCursor_LambdaExpr) {
      walk(x, [&](CXCursor part) { note(part, "lambda"); });
      return;
    }
    if (x.kind == CXCursor_ReturnStmt || x.kind == CXCursor_VarDecl) {
      for (auto expr : children(x))
        if (clang_isExpression(expr.kind))
          value(expr, x.kind == CXCursor_ReturnStmt ? "return" : "initializer");
    } else if (x.kind == CXCursor_UnaryOperator &&
               clang_getCursorUnaryOperatorKind(x) == CXUnaryOperator_AddrOf) {
      walk(x, [&](CXCursor part) { note(part, "address"); });
    } else if (x.kind == CXCursor_BinaryOperator &&
               clang_getCursorBinaryOperatorKind(x) ==
                   CXBinaryOperator_Assign) {
      auto args = children(x);
      if (args.size() == 2 && !binding(args[0], args[1], fn))
        value(args[1], "assignment");
    } else if (x.kind == CXCursor_CallExpr) {
      auto target = clang_getCursorReferenced(x);
      int count = clang_Cursor_getNumArguments(x);
      if (target.kind == CXCursor_CXXMethod && name(target) == "operator=" &&
          count == 2) {
        auto lhs = clang_Cursor_getArgument(x, 0);
        auto rhs = clang_Cursor_getArgument(x, 1);
        if (!binding(lhs, rhs, fn))
          value(rhs, "assignment");
      } else if (name(target) != "operator->" && name(target) != "operator*") {
        for (int i = 0; i < count; ++i)
          value(clang_Cursor_getArgument(x, i), "argument");
      }
    }
    for (auto part : children(x))
      visit(part, fn);
  }
};
} // namespace field_escape

string fieldEscapes(CXCursor fn) {
  field_escape::Collector collector;
  collector.visit(fn, fn);
  return arr(collector.rows);
}

} // namespace lifegraph::project
