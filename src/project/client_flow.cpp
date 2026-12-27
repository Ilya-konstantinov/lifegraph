#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/expressions.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <set>

namespace lifegraph::project {
using namespace std;
// Caller-side evidence. Only automatic objects in the same outer block
// participate in a single reverse-declaration destruction order.
namespace client_flow {
using ctors::unwrap;
struct Extractor {
  Rows locals, moves, calls, unknown;
  set<string> objects, handles;
  vector<CXCursor> accepted;

  string local(CXCursor ref) const {
    if (ref.kind != CXCursor_DeclRefExpr)
      return {};
    auto key = id(clang_getCursorReferenced(ref));
    return objects.contains(key) ? key : "";
  }

  void declaration(CXCursor v) {
    if (v.kind != CXCursor_VarDecl ||
        clang_Cursor_hasVarDeclGlobalStorage(v) != 0)
      return;
    auto t = clang_getCanonicalType(clang_getCursorType(v));
    if (t.kind != CXType_Record || id(v).empty())
      return;
    string dst = id(v);
    auto init = clang_Cursor_getVarDeclInitializer(v);
    Rows depends;
    set<string> seen;
    if (!clang_Cursor_isNull(init))
      walk(init, [&](CXCursor x) {
        auto key = local(x);
        if (!key.empty() && seen.insert(key).second)
          depends.push_back(q(key));
      });
    objects.insert(dst);
    locals.push_back(obj({{"id", q(dst)},
                          {"name", q(name(v))},
                          {"depends", arr(depends)},
                          {"location", q(loc(v))}}));
    if (wrapperMode(t) != "shared_ptr")
      return;
    handles.insert(dst);
    if (clang_Cursor_isNull(init))
      return;
    auto call = stripConstructor(init);
    if (!isMove(call))
      return;
    auto member = unwrap(clang_Cursor_getArgument(call, 0));
    if (member.kind != CXCursor_MemberRefExpr)
      return;
    auto f = clang_getCursorReferenced(member);
    auto base = children(member);
    if (f.kind != CXCursor_FieldDecl || base.size() != 1 ||
        !clang_equalTypes(t, clang_getCanonicalType(clang_getCursorType(f))))
      return;
    auto root = local(unwrap(base.front()));
    if (!root.empty())
      moves.push_back(obj({{"root", q(root)},
                           {"field", q(id(f))},
                           {"dst", q(dst)},
                           {"location", q(loc(member))}}));
  }

  void call(CXCursor x) {
    auto target = clang_getCursorReferenced(x);
    int n = clang_Cursor_getNumArguments(x);
    if (n <= 0)
      return;
    if (name(target) == "operator->" && systemDecl(target) && n == 1) {
      auto ref = unwrap(clang_Cursor_getArgument(x, 0));
      if (handles.contains(local(ref)))
        accepted.push_back(ref);
      return;
    }
    if (isMove(x) ||
        (target.kind != CXCursor_FunctionDecl &&
         target.kind != CXCursor_CXXMethod) ||
        (target.kind == CXCursor_CXXMethod &&
         clang_CXXMethod_isVirtual(target)) ||
        name(target).starts_with("operator") || id(target).empty())
      return;
    Rows args;
    bool tracked = false;
    for (int i = 0; i < n; ++i) {
      auto arg = stripConstructor(clang_Cursor_getArgument(x, i));
      if (isMove(arg))
        arg = unwrap(clang_Cursor_getArgument(arg, 0));
      auto key = local(arg);
      args.push_back(q(key));
      if (handles.contains(key)) {
        accepted.push_back(arg);
        tracked = true;
      }
    }
    if (tracked)
      calls.push_back(obj({{"callee", q(functionId(target))},
                           {"args", arr(args)},
                           {"location", q(loc(x))}}));
  }

  void visit(CXCursor x, bool nested = false) {
    nested = nested || x.kind == CXCursor_LambdaExpr ||
             x.kind == CXCursor_ClassDecl || x.kind == CXCursor_StructDecl;
    if (!nested && x.kind == CXCursor_CallExpr)
      call(x);
    if (x.kind == CXCursor_DeclRefExpr || x.kind == CXCursor_VariableRef) {
      auto key = id(clang_getCursorReferenced(x));
      if (handles.contains(key)) {
        if (!nested)
          for (auto ref : accepted)
            if (clang_equalCursors(x, ref))
              return;
        unknown.push_back(obj({{"id", q(key)}, {"location", q(loc(x))}}));
      }
    }
    for (auto c : children(x))
      visit(c, nested);
  }
};
} // namespace client_flow
string clientFlow(CXCursor fn) {
  client_flow::Extractor e;
  for (auto body : children(fn))
    if (body.kind == CXCursor_CompoundStmt) {
      for (auto stmt : children(body))
        if (stmt.kind == CXCursor_DeclStmt)
          for (auto var : children(stmt))
            e.declaration(var);
      if (!e.moves.empty())
        e.visit(body);
    }
  if (e.moves.empty())
    return "null";
  return obj({{"locals", arr(e.locals)},
              {"moves", arr(e.moves)},
              {"calls", arr(e.calls)},
              {"unknown", arr(e.unknown)}});
}

} // namespace lifegraph::project
