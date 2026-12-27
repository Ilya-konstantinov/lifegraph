#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// These are syntactic occurrences in
// source order, not a control-flow trace or a guarantee of execution.
namespace events {
struct Occurrence {
  unsigned offset;
  string json;
};

// Read the exact spelling from libclang's already parsed source buffer.
// Expansion ranges may collapse for macros. Do not invent an alias then.
string spelling(CXCursor expr) {
  auto range = clang_getCursorExtent(expr);
  CXFile first{}, last{};
  unsigned begin = 0, end = 0;
  clang_getExpansionLocation(clang_getRangeStart(range), &first, nullptr,
                             nullptr, &begin);
  clang_getExpansionLocation(clang_getRangeEnd(range), &last, nullptr, nullptr,
                             &end);
  if (!first || first != last || begin >= end)
    return {};
  size_t size = 0;
  auto bytes = clang_getFileContents(clang_Cursor_getTranslationUnit(expr),
                                     first, &size);
  return bytes && end <= size ? string(bytes + begin, end - begin) : string{};
}

// Connect a callback payload allocated as new S(args...) to S fields.
// This is evidence for review only. The callback may receive a different
// payload, and re-evaluating the same expression can yield a new generation.
Rows payloads(CXCursor call) {
  Rows result;
  for (int i = 0; i < clang_Cursor_getNumArguments(call); ++i) {
    auto arg = ctors::unwrap(clang_Cursor_getArgument(call, i));
    auto var = clang_getCursorReferenced(arg);
    if (arg.kind != CXCursor_DeclRefExpr || var.kind != CXCursor_VarDecl)
      continue;
    for (auto init : children(var)) {
      if (init.kind != CXCursor_CXXNewExpr)
        continue;
      for (auto construct : children(init)) {
        auto ctor =
            clang_getCursorDefinition(clang_getCursorReferenced(construct));
        if (construct.kind != CXCursor_CallExpr ||
            ctor.kind != CXCursor_Constructor)
          continue;
        ctors::initializers(ctor, [&](CXCursor field, CXCursor param) {
          if (param.kind != CXCursor_DeclRefExpr)
            return;
          auto decl = clang_getCursorReferenced(param);
          if (decl.kind != CXCursor_ParmDecl)
            return;
          for (int j = 0; j < clang_Cursor_getNumArguments(ctor) &&
                          j < clang_Cursor_getNumArguments(construct);
               ++j) {
            if (!clang_equalCursors(decl, clang_Cursor_getArgument(ctor, j)))
              continue;
            auto actual = ctors::unwrap(clang_Cursor_getArgument(construct, j));
            result.push_back(obj({{"field", q(id(field))},
                                  {"source", q(spelling(actual))},
                                  {"argument", to_string(i)},
                                  {"location", q(loc(actual))},
                                  {"initializer", q(loc(param))}}));
          }
        });
      }
    }
  }
  return result;
}

void record(CXCursor call, vector<Occurrence> &out) {
  auto target = clang_getCursorReferenced(call);
  auto site = call;
  string receiver, receiverID;
  auto xs = children(call);
  if (!xs.empty()) {
    auto member = ctors::unwrap(xs.front());
    if (member.kind == CXCursor_MemberRefExpr &&
        target.kind == CXCursor_CXXMethod) {
      site = member;
      auto base = children(member);
      auto expr = clang_getNullCursor();
      for (auto part : base)
        if (clang_isExpression(part.kind)) {
          expr = ctors::unwrap(part);
          break;
        }
      if (clang_Cursor_isNull(expr) || expr.kind == CXCursor_CXXThisExpr) {
        if (!clang_CXXMethod_isStatic(target))
          receiver = "this";
      } else {
        // A smart pointer may insert one or more implicit operator-> calls.
        while (expr.kind == CXCursor_CallExpr && name(expr) == "operator->" &&
               clang_Cursor_getNumArguments(expr) == 1) {
          auto next = ctors::unwrap(clang_Cursor_getArgument(expr, 0));
          if (clang_equalCursors(next, expr))
            break;
          expr = next;
        }
        receiver = spelling(expr);
        auto decl = clang_getCursorReferenced(expr);
        if ((expr.kind == CXCursor_MemberRefExpr ||
             expr.kind == CXCursor_DeclRefExpr) &&
            (decl.kind == CXCursor_FieldDecl || decl.kind == CXCursor_VarDecl ||
             decl.kind == CXCursor_ParmDecl)) {
          receiverID = id(decl);
          if (receiver.empty())
            receiver = name(decl);
        }
      }
    }
  }
  Rows callbacks;
  for (int i = 0; i < clang_Cursor_getNumArguments(call); ++i) {
    auto arg = ctors::unwrap(clang_Cursor_getArgument(call, i));
    if (arg.kind == CXCursor_UnaryOperator &&
        clang_getCursorUnaryOperatorKind(arg) == CXUnaryOperator_AddrOf) {
      auto parts = children(arg);
      if (parts.size() == 1)
        arg = ctors::unwrap(parts.front());
    }
    auto ref = clang_getCursorReferenced(arg);
    if (arg.kind == CXCursor_DeclRefExpr && ref.kind == CXCursor_FunctionDecl &&
        !id(ref).empty())
      callbacks.push_back(q(id(ref)));
  }
  unsigned offset = 0;
  clang_getExpansionLocation(clang_getCursorLocation(site), nullptr, nullptr,
                             nullptr, &offset);
  out.push_back(
      {offset,
       obj({{"callee",
             q(clang_Cursor_isNull(target) ? name(call) : qualified(target))},
            {"usr", q(id(target))},
            {"location", q(loc(site))},
            {"receiver", q(receiver)},
            {"receiver_id", q(receiverID)},
            {"arity", to_string(clang_Cursor_getNumArguments(call))},
            {"callbacks", arr(callbacks)},
            {"payloads", callbacks.empty() ? "[]" : arr(payloads(call))},
            {"offset", to_string(offset)}})});
}

void visit(CXCursor node, vector<Occurrence> &out) {
  if (node.kind == CXCursor_CallExpr)
    record(node, out);
  if (node.kind == CXCursor_StructDecl || node.kind == CXCursor_ClassDecl ||
      node.kind == CXCursor_FunctionDecl || node.kind == CXCursor_CXXMethod)
    return;
  for (auto c : children(node)) {
    // Capture initializers execute here. The lambda's body does not.
    if (node.kind == CXCursor_LambdaExpr && c.kind == CXCursor_CompoundStmt)
      continue;
    visit(c, out);
  }
}

string collect(CXCursor fn) {
  vector<Occurrence> found;
  for (auto c : children(fn))
    if (c.kind == CXCursor_CompoundStmt || c.kind == CXCursor_CXXTryStmt)
      visit(c, found);
  stable_sort(found.begin(), found.end(),
              [](const auto &a, const auto &b) { return a.offset < b.offset; });
  Rows result;
  result.reserve(found.size());
  for (auto &item : found)
    result.push_back(std::move(item.json));
  return arr(result);
}
} // namespace events

} // namespace lifegraph::project
