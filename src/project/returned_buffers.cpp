#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/expressions.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>

namespace lifegraph::project {
using namespace std;
// Collect review evidence for an owning buffer and a sibling built from data().
// Do not infer the retention policy of the sibling's constructor.
namespace returned_buffers {
using ctors::unwrap;
string variable(CXCursor x) {
  x = ctors::sharedCopy(x);
  if (x.kind != CXCursor_DeclRefExpr)
    return {};
  return id(clang_getCursorReferenced(x));
}
bool emptySlot(CXCursor x) {
  x = unwrap(x);
  if (x.kind == CXCursor_InitListExpr)
    return children(x).empty();
  auto t = clang_getCursorReferenced(x);
  return x.kind == CXCursor_CallExpr && t.kind == CXCursor_Constructor &&
         clang_CXXConstructor_isDefaultConstructor(t) &&
         clang_Cursor_getNumArguments(x) == 0;
}
struct Candidate {
  CXCursor var;
  string key, client, issue;
  Rows returns, borrows, accesses;
  int slot = -1, sibling = -1;
  void reject(CXCursor x, string why) {
    if (issue.empty())
      issue = why + " · " + loc(x);
  }
  void scan(CXCursor fn, const vector<Field> &fs) {
    // Each accepted reference is accounted for once. Reject copies, rebinding,
    // capture and publishing the holder itself even on an error path.
    int refs = 0, allowed = 0;
    int clientRefs = 0, arrows = 0;
    CXCursor borrow = clang_getNullCursor();
    walk(fn, [&](CXCursor x) {
      if (x.kind == CXCursor_DeclRefExpr && variable(x) == key)
        ++refs;
      if (x.kind == CXCursor_CallExpr && name(x) == "operator*" &&
          clang_Cursor_getNumArguments(x) == 1 &&
          variable(clang_Cursor_getArgument(x, 0)) == key) {
        ++allowed;
        accesses.push_back(q(loc(x)));
        if (!borrows.empty())
          reject(x, "buffer accessed after exposing its address");
      }
      CXCursor rhs = clang_getNullCursor();
      string dest;
      if (x.kind == CXCursor_VarDecl) {
        dest = id(x);
        for (auto c : children(x))
          if (clang_isExpression(c.kind))
            rhs = unwrap(c);
      } else if (x.kind == CXCursor_CallExpr && name(x) == "operator=" &&
                 clang_Cursor_getNumArguments(x) == 2) {
        dest = variable(clang_Cursor_getArgument(x, 0));
        rhs = unwrap(clang_Cursor_getArgument(x, 1));
      }
      if (dest.empty())
        return;
      if (dest == client)
        reject(x, "consumer overwritten");
      if (!sharedFactory(rhs))
        return;
      walk(rhs, [&](CXCursor call) {
        if (call.kind != CXCursor_CallExpr || name(call) != "data" ||
            clang_Cursor_getNumArguments(call) != 0)
          return;
        auto parts = children(call);
        if (parts.empty())
          return;
        auto base = children(parts.front());
        if (base.size() != 1)
          return;
        auto op = unwrap(base[0]);
        if (op.kind != CXCursor_CallExpr || name(op) != "operator->" ||
            clang_Cursor_getNumArguments(op) != 1 ||
            variable(clang_Cursor_getArgument(op, 0)) != key)
          return;
        ++allowed;
        client = dest;
        borrow = call;
        borrows.push_back(q(loc(call)));
      });
    });
    if (borrows.empty())
      return;
    if (borrows.size() != 1)
      reject(var, "buffer address exposed multiple times");
    bool issued = false;
    vector<CXCursor> paths;
    walk(fn, [&](CXCursor x) {
      if (clang_equalCursors(x, borrow))
        issued = true;
      if (issued && x.kind == CXCursor_DeclRefExpr && variable(x) == client)
        ++clientRefs;
      if (issued && x.kind == CXCursor_CallExpr && name(x) == "operator->" &&
          clang_Cursor_getNumArguments(x) == 1 &&
          variable(clang_Cursor_getArgument(x, 0)) == client)
        ++arrows;
      if (x.kind != CXCursor_ReturnStmt)
        return;
      auto expr = children(x);
      if (expr.size() != 1 ||
          unwrap(expr.front()).kind != CXCursor_InitListExpr) {
        reject(x, "unsupported return expression");
        return;
      }
      auto list = unwrap(expr.front());
      paths.push_back(list);
      auto values = children(list);
      if (values.size() != fs.size()) {
        reject(x, "incomplete aggregate");
        return;
      }
      for (int i = 0; i < (int)values.size(); ++i)
        if (variable(values[i]) == key) {
          if (!issued)
            reject(x, "return before exposing the buffer address");
          ++allowed;
          slot = i;
          for (int j = 0; j < (int)values.size(); ++j)
            if (variable(values[j]) == client)
              sibling = j;
          returns.push_back(q(loc(x)));
        }
    });
    // A reference for the returned slot and direct accesses via operator->.
    if (clientRefs != arrows + 1)
      reject(var, "additional use of the consumer");
    if (refs != allowed)
      reject(var, "additional use of the owner");
    if (slot < 0 || sibling < 0 || returns.size() != 1) {
      reject(var, "ambiguous transfer");
      return;
    }
    if (fs[slot].mode != "shared_ptr" || fs[sibling].mode != "shared_ptr" ||
        !clang_equalTypes(
            clang_getCanonicalType(clang_getCursorType(var)),
            clang_getCanonicalType(clang_getCursorType(fs[slot].cursor))))
      reject(var, "incompatible field types");
    for (auto list : paths) {
      auto values = children(list);
      if (values.size() == fs.size() && variable(values[slot]) != key &&
          !emptySlot(values[slot]))
        reject(list, "different owner on another path");
    }
  }
};
} // namespace returned_buffers
string returnedBuffers(CXCursor fn) {
  using namespace returned_buffers;
  auto result = clang_getCanonicalType(clang_getCursorResultType(fn));
  if (result.kind != CXType_Record)
    return "[]";
  auto rec = clang_getCursorDefinition(clang_getTypeDeclaration(result));
  if (external(rec) || rec.kind != CXCursor_StructDecl)
    return "[]";
  auto fs = fields(rec);
  int strong = 0;
  for (auto &f : fs)
    if (f.mode == "shared_ptr")
      ++strong;
  if (strong < 2)
    return "[]";
  for (auto c : children(rec))
    if (c.kind == CXCursor_CXXBaseSpecifier || c.kind == CXCursor_Constructor)
      return "[]";
  Rows rows;
  for (auto body : children(fn))
    if (body.kind == CXCursor_CompoundStmt)
      for (auto stmt : children(body))
        if (stmt.kind == CXCursor_DeclStmt)
          for (auto var : children(stmt)) {
            if (var.kind != CXCursor_VarDecl ||
                clang_Cursor_hasVarDeclGlobalStorage(var) != 0)
              continue;
            auto type = clang_getCanonicalType(clang_getCursorType(var));
            if (wrapperMode(type) != "shared_ptr")
              continue;
            auto target = clang_getTypeDeclaration(
                clang_Type_getTemplateArgumentAsType(type, 0));
            if (name(target) != "vector" || !systemDecl(target))
              continue;
            for (auto init : children(var))
              if (clang_isExpression(init.kind) &&
                  sharedFactory(unwrap(init))) {
                Candidate c{};
                c.var = var;
                c.key = id(var);
                c.scan(fn, fs);
                if (c.borrows.empty())
                  continue;
                rows.push_back(
                    obj({{"record", q(id(rec))},
                         {"name", q(name(var))},
                         {"allocation", q(loc(var))},
                         {"field", q(c.slot < 0 ? "" : id(fs[c.slot].cursor))},
                         {"consumer",
                          q(c.sibling < 0 ? "" : id(fs[c.sibling].cursor))},
                         {"borrows", arr(c.borrows)},
                         {"accesses", arr(c.accesses)},
                         {"returns", arr(c.returns)},
                         {"issue", q(c.issue)}}));
              }
          }
  return arr(rows);
}

} // namespace lifegraph::project
