#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// Only extract straight-line operations.
// Matching the sequence to a particular lock/refcount contract is separate.
string workerFacts(CXCursor fn) {
  using ctors::unwrap;
  if (fn.kind != CXCursor_FunctionDecl || clang_Cursor_isVariadic(fn) ||
      clang_getCanonicalType(clang_getCursorResultType(fn)).kind !=
          CXType_Void ||
      clang_Cursor_getNumArguments(fn) != 1)
    return "null";
  auto param = clang_Cursor_getArgument(fn, 0);
  auto pointer = clang_getCanonicalType(clang_getCursorType(param));
  if (pointer.kind != CXType_Pointer ||
      clang_isVolatileQualifiedType(pointer) ||
      clang_getPointeeType(pointer).kind != CXType_Record ||
      name(param).empty())
    return "null";
  auto state = clang_getTypeDeclaration(clang_getPointeeType(pointer));
  auto body = clang_getNullCursor();
  for (auto c : children(fn)) {
    if (c.kind == CXCursor_CompoundStmt)
      body = c;
    else if (c.kind != CXCursor_ParmDecl && c.kind != CXCursor_NamespaceRef)
      return "null";
  }
  if (clang_Cursor_isNull(body))
    return "null";
  auto direct = [](CXCursor x, CXCursor decl) {
    return x.kind == CXCursor_DeclRefExpr && !clang_Cursor_isNull(decl) &&
           clang_equalCursors(clang_getCursorReferenced(x), decl);
  };
  auto stateField = [&](CXCursor x) {
    auto field = clang_getCursorReferenced(x);
    auto parts = children(x);
    return x.kind == CXCursor_MemberRefExpr &&
           field.kind == CXCursor_FieldDecl &&
           id(clang_getCursorSemanticParent(field)) == id(state) &&
           parts.size() == 1 && direct(unwrap(parts.front()), param);
  };
  Rows ops;
  auto local = clang_getNullCursor();
  for (auto stmt : children(body)) {
    auto parts = children(stmt);
    if (stmt.kind == CXCursor_DeclStmt) {
      if (!clang_Cursor_isNull(local) || parts.size() != 1 ||
          parts.front().kind != CXCursor_VarDecl)
        return "null";
      local = parts.front();
      auto type = clang_getCanonicalType(clang_getCursorType(local));
      if (clang_Cursor_hasVarDeclGlobalStorage(local) != 0 ||
          type.kind != CXType_Pointer || clang_isVolatileQualifiedType(type) ||
          clang_getPointeeType(type).kind != CXType_Record ||
          name(local).empty())
        return "null";
      auto init = clang_getNullCursor();
      for (auto node : children(local)) {
        if (node.kind == CXCursor_TypeRef || node.kind == CXCursor_NamespaceRef)
          continue;
        if (!clang_isExpression(node.kind) || !clang_Cursor_isNull(init))
          return "null";
        init = unwrap(node);
      }
      if (clang_Cursor_isNull(init) || !stateField(init))
        return "null";
      auto field = clang_getCursorReferenced(init);
      if (!clang_equalTypes(type,
                            clang_getCanonicalType(clang_getCursorType(field))))
        return "null";
      ops.push_back(obj({{"kind", q("load")},
                         {"field", q(qualified(field))},
                         {"local", q(name(local))},
                         {"location", q(loc(init))}}));
      continue;
    }
    if (stmt.kind != CXCursor_CallExpr ||
        clang_Cursor_getNumArguments(stmt) != 0 || parts.size() != 1 ||
        parts.front().kind != CXCursor_MemberRefExpr)
      return "null";
    auto method = clang_getCursorReferenced(stmt);
    auto member = parts.front();
    auto bases = children(member);
    if (method.kind != CXCursor_CXXMethod || clang_CXXMethod_isStatic(method) ||
        clang_CXXMethod_isVirtual(method) || clang_Cursor_isVariadic(method) ||
        clang_Cursor_getNumArguments(method) != 0 || bases.size() != 1 ||
        !clang_equalCursors(clang_getCursorReferenced(member), method))
      return "null";
    auto base = unwrap(bases.front());
    string receiver;
    if (direct(base, param))
      receiver = "this";
    else if (direct(base, local))
      receiver = name(local);
    else if (stateField(base) &&
             clang_getCanonicalType(clang_getCursorType(base)).kind ==
                 CXType_Record)
      receiver = qualified(clang_getCursorReferenced(base));
    else
      return "null";
    unsigned offset = 0;
    clang_getExpansionLocation(clang_getCursorLocation(member), nullptr,
                               nullptr, nullptr, &offset);
    ops.push_back(obj({{"kind", q("call")},
                       {"callee", q(qualified(method))},
                       {"receiver", q(receiver)},
                       {"location", q(loc(member))},
                       {"offset", to_string(offset)}}));
  }
  return ops.empty() ? "null" : arr(ops);
}

} // namespace lifegraph::project
