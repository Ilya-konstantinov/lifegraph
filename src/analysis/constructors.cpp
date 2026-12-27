#include "lifegraph/analysis/constructors.hpp"
#include <algorithm>

namespace lifegraph {
using namespace std;
// Observe simple assignments in a constructor body. A single observed
// binding is evidence for review, never a proof of permanent identity.
Bindings bindings(CXCursor root) {
  Bindings result;
  for (auto ctor : children(root)) {
    if (ctor.kind != CXCursor_Constructor)
      continue;
    auto def = clang_getCursorDefinition(ctor);
    if (clang_Cursor_isNull(def))
      continue;
    for (auto body : children(def))
      if (body.kind == CXCursor_CompoundStmt)
        for (auto stmt : children(body)) {
          vector<CXCursor> operands;
          if (stmt.kind == CXCursor_CallExpr && name(stmt) == "operator=" &&
              clang_Cursor_getNumArguments(stmt) == 2)
            operands = {clang_Cursor_getArgument(stmt, 0),
                        clang_Cursor_getArgument(stmt, 1)};
          else if (!sharedFields.empty() &&
                   stmt.kind == CXCursor_BinaryOperator &&
                   clang_getCursorBinaryOperatorKind(stmt) ==
                       CXBinaryOperator_Assign) {
            operands = children(stmt);
            if (operands.size() != 2 ||
                field(clang_getCursorReferenced(operands[0])).mode != "shared")
              continue;
          } else
            continue;
          vector<CXCursor> refs[2];
          bool simple = true;
          for (int i = 0; i < 2; ++i)
            walk(operands[i], [&](CXCursor x) {
              if (x.kind == CXCursor_MemberRefExpr &&
                  clang_getCursorReferenced(x).kind == CXCursor_FieldDecl)
                refs[i].push_back(clang_getCursorReferenced(x));
              else if (x.kind != CXCursor_UnexposedExpr &&
                       x.kind != CXCursor_CXXThisExpr &&
                       x.kind != CXCursor_DeclRefExpr &&
                       !(x.kind == CXCursor_CallExpr &&
                         name(x) == "operator->"))
                simple = false;
              if (x.kind == CXCursor_DeclRefExpr && name(x) != "operator->")
                simple = false;
            });
          if (!simple || refs[0].size() != 2 || refs[1].size() != 1)
            continue;
          auto src = refs[0][1], dst = refs[1][0];
          if (id(clang_getCursorSemanticParent(src)) == id(root) &&
              id(clang_getCursorSemanticParent(dst)) == id(root))
            result[{id(src), id(refs[0][0])}][name(dst)] = where(stmt);
        }
  }
  return result;
}
namespace ctors {
CXCursor unwrap(CXCursor x) {
  while (x.kind == CXCursor_UnexposedExpr || x.kind == CXCursor_ParenExpr) {
    auto inner = children(x);
    if (inner.size() != 1)
      break;
    x = inner.front();
  }
  return x;
}

CXCursor sharedCopy(CXCursor x) {
  x = unwrap(x);
  auto ctor = clang_getCursorReferenced(x);
  if (x.kind == CXCursor_CallExpr && ctor.kind == CXCursor_Constructor &&
      clang_CXXConstructor_isCopyConstructor(ctor) &&
      clang_Cursor_getNumArguments(x) == 1 &&
      isShared(wrapperMode(clang_getCanonicalType(clang_getCursorType(x)))))
    return unwrap(clang_Cursor_getArgument(x, 0));
  return x;
}

Summary summarize(CXCursor ctor) {
  Summary s{{}, where(ctor)};
  initializers(ctor, [&](CXCursor dest, CXCursor expr) {
    auto f = field(dest);
    auto type = clang_getCanonicalType(clang_getCursorType(dest));
    Form form;
    if (isShared(f.mode)) {
      form = Form::shared;
      expr = sharedCopy(expr);
    } else if (type.kind == CXType_Pointer)
      form = Form::address;
    else if (type.kind == CXType_LValueReference)
      form = Form::reference;
    else
      return;
    if (expr.kind != CXCursor_DeclRefExpr)
      return;
    auto p = clang_getCursorReferenced(expr);
    if (p.kind != CXCursor_ParmDecl)
      return;
    auto t = clang_getCanonicalType(clang_getCursorType(p));
    if (form == Form::reference && t.kind != CXType_LValueReference)
      return;
    if (form == Form::address && t.kind != CXType_Pointer)
      return;
    if (form == Form::shared &&
        !clang_equalTypes(type,
                          clang_getCanonicalType(clang_getCursorType(expr))))
      return;
    for (int i = 0; i < clang_Cursor_getNumArguments(ctor); ++i)
      if (clang_equalCursors(p, clang_Cursor_getArgument(ctor, i)))
        s.fields.emplace(id(dest), Transfer{i, form});
  });
  return s;
}

void recordWrite(CXCursor node, Index &index) {
  CXCursor lhs = clang_getNullCursor();
  if (node.kind == CXCursor_BinaryOperator &&
      clang_getCursorBinaryOperatorKind(node) == CXBinaryOperator_Assign) {
    auto operands = children(node);
    if (operands.size() == 2)
      lhs = unwrap(operands[0]);
  } else if (node.kind == CXCursor_CallExpr && name(node) == "operator=" &&
             clang_Cursor_getNumArguments(node) == 2)
    lhs = unwrap(clang_Cursor_getArgument(node, 0));
  else if (node.kind == CXCursor_CallExpr &&
           (name(node) == "reset" || name(node) == "swap")) {
    auto call = children(node);
    if (call.empty())
      return;
    auto receiver = children(call[0]);
    if (receiver.size() == 1)
      lhs = unwrap(receiver[0]);
  }
  if (lhs.kind != CXCursor_MemberRefExpr)
    return;
  auto dst = clang_getCursorReferenced(lhs);
  if (dst.kind != CXCursor_FieldDecl)
    return;
  auto base = children(lhs);
  if (base.empty() ||
      (base.size() == 1 && base.front().kind == CXCursor_CXXThisExpr))
    index.localWrites[id(dst)].insert(where(node));
  else if (base.size() == 1) {
    auto receiver = unwrap(base.front());
    if (receiver.kind == CXCursor_MemberRefExpr)
      index.writes[{id(clang_getCursorReferenced(receiver)), id(dst)}].insert(
          where(node));
  }
}

void collect(CXCursor scope, Index &index) {
  for (auto c : children(scope)) {
    if (clang_Location_isInSystemHeader(clang_getCursorLocation(c)))
      continue;
    if (c.kind == CXCursor_Constructor || c.kind == CXCursor_CXXMethod ||
        c.kind == CXCursor_Destructor || c.kind == CXCursor_FunctionDecl)
      for (auto body : children(c))
        if (body.kind == CXCursor_CompoundStmt)
          walk(body, [&](CXCursor x) { recordWrite(x, index); });
    if (c.kind == CXCursor_Constructor && clang_isCursorDefinition(c) &&
        !id(c).empty()) {
      auto s = summarize(c);
      auto [it, inserted] = index.summaries.try_emplace(id(c), s);
      if (!inserted && it->second.fields != s.fields)
        it->second.conflict = true;
    } else if (c.kind == CXCursor_Namespace || c.kind == CXCursor_StructDecl ||
               c.kind == CXCursor_ClassDecl || c.kind == CXCursor_LinkageSpec)
      collect(c, index);
  }
}

// Only actuals denoting this object's own fields are eligible. In particular,
// copying a value parameter or using other.x cannot prove identity with
// this->x.
string actual(CXCursor x, Form form, CXCursor root) {
  x = unwrap(x);
  if (form == Form::address) {
    if (x.kind != CXCursor_UnaryOperator ||
        clang_getCursorUnaryOperatorKind(x) != CXUnaryOperator_AddrOf)
      return {};
    auto args = children(x);
    if (args.size() != 1)
      return {};
    x = unwrap(args.front());
  } else if (form == Form::shared)
    x = sharedCopy(x);
  if (x.kind != CXCursor_MemberRefExpr)
    return {};
  auto owner = clang_getCursorReferenced(x);
  if (owner.kind != CXCursor_FieldDecl ||
      id(clang_getCursorSemanticParent(owner)) != id(root))
    return {};
  auto base = children(x);
  if (!base.empty() &&
      (base.size() != 1 || base.front().kind != CXCursor_CXXThisExpr))
    return {};
  auto mode = field(owner).mode;
  if (form == Form::shared ? !isShared(mode) : mode != "value")
    return {};
  return name(owner);
}

Result instantiate(CXCursor root, const Index &index) {
  Result result;
  // Multiple root constructors must agree. An omitted or unmodelled initializer
  // is not evidence that the binding from another constructor applies.
  vector<set<string>> initialized;
  for (auto ctor : children(root)) {
    if (ctor.kind != CXCursor_Constructor || clang_CXXMethod_isDeleted(ctor))
      continue;
    auto def = clang_getCursorDefinition(ctor);
    initialized.emplace_back();
    if (clang_Cursor_isNull(def))
      continue;
    initializers(def, [&](CXCursor receiver, CXCursor call) {
      auto outer = field(receiver);
      if (outer.mode != "value" || call.kind != CXCursor_CallExpr)
        return;
      auto target = clang_getCursorReferenced(call);
      if (target.kind != CXCursor_Constructor ||
          clang_Location_isInSystemHeader(clang_getCursorLocation(target)))
        return;
      initialized.back().insert(id(receiver));
      auto entry = index.summaries.find(id(target));
      for (auto &dep : fields(outer.record)) {
        if (dep.mode != "raw/ref" && !isShared(dep.mode))
          continue;
        auto key = make_pair(id(receiver), id(dep.cursor));
        if (entry == index.summaries.end() || entry->second.conflict ||
            !entry->second.fields.contains(key.second)) {
          result.unresolved.insert(key);
          continue;
        }
        auto &summary = entry->second;
        auto [i, form] = summary.fields.at(key.second);
        string owner;
        if (i < clang_Cursor_getNumArguments(call))
          owner = actual(clang_Cursor_getArgument(call, i), form, root);
        if (owner.empty())
          result.unresolved.insert(key);
        else
          result.known[key][owner] = where(call) + " → " + summary.location +
                                     " · argument " + to_string(i + 1);
      }
    });
  }
  for (auto &[key, sites] : result.known)
    for (auto &init : initialized)
      if (!init.contains(key.first))
        result.unresolved.insert(key);
  return result;
}
} // namespace ctors

} // namespace lifegraph
