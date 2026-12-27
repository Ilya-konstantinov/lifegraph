#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/expressions.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <set>

namespace lifegraph::project {
using namespace std;
// Function summaries use zero-based formal parameter slots. A make_shared
// argument is evidence of a possible dependency, not proof of retention.
namespace param_flow {
struct Extractor {
  vector<CXCursor> params;
  set<int> owners;
  Rows stores, unknown, forwards;
  vector<CXCursor> recognized;

  int slot(CXCursor x) const {
    if (x.kind == CXCursor_DeclRefExpr) {
      auto ref = clang_getCursorReferenced(x);
      if (ref.kind == CXCursor_ParmDecl)
        for (size_t i = 0; i < params.size(); ++i)
          if (clang_equalCursors(ref, params[i]))
            return static_cast<int>(i);
    }
    return -1;
  }

  CXCursor argument(CXCursor x) const {
    x = ctors::sharedCopy(x);
    auto target = clang_getCursorReferenced(x);
    if (x.kind == CXCursor_CallExpr && target.kind == CXCursor_Constructor &&
        clang_CXXConstructor_isMoveConstructor(target) &&
        clang_Cursor_getNumArguments(x) == 1 &&
        wrapperMode(clang_getCanonicalType(clang_getCursorType(x))) ==
            "shared_ptr")
      x = ctors::unwrap(clang_Cursor_getArgument(x, 0));
    target = clang_getCursorReferenced(x);
    if (x.kind == CXCursor_CallExpr && name(target) == "move" &&
        systemDecl(target) && qualified(target).starts_with("std::") &&
        clang_Cursor_getNumArguments(x) == 1)
      x = ctors::unwrap(clang_Cursor_getArgument(x, 0));
    return x;
  }

  void store(CXCursor x) {
    auto lhs = ctors::unwrap(clang_Cursor_getArgument(x, 0));
    auto member = clang_getCursorReferenced(lhs);
    if (lhs.kind != CXCursor_MemberRefExpr ||
        member.kind != CXCursor_FieldDecl ||
        field(member).mode != "shared_ptr" || id(member).empty())
      return;
    auto parts = children(lhs);
    if (parts.size() != 1)
      return;
    int dst = slot(ctors::unwrap(parts.front()));
    if (dst < 0 ||
        clang_getCanonicalType(clang_getCursorType(params[dst])).kind !=
            CXType_LValueReference)
      return;
    auto rhs = ctors::unwrap(clang_Cursor_getArgument(x, 1));
    bool construction = sharedFactory(rhs);
    int count = construction ? clang_Cursor_getNumArguments(rhs) : 1;
    for (int i = 0; i < count; ++i) {
      auto ref =
          argument(construction ? clang_Cursor_getArgument(rhs, i) : rhs);
      int src = slot(ref);
      if (src == dst || !owners.contains(src))
        continue;
      recognized.push_back(ref);
      stores.push_back(obj({{"src", to_string(src)},
                            {"dst", to_string(dst)},
                            {"field", q(id(member))},
                            {"location", q(loc(x))},
                            {"kind", q(construction ? "construct" : "copy")}}));
    }
  }

  void call(CXCursor x) {
    auto target = clang_getCursorReferenced(x);
    int count = clang_Cursor_getNumArguments(x);
    if (count == 1 && name(target) == "operator->" && systemDecl(target)) {
      auto ref = ctors::unwrap(clang_Cursor_getArgument(x, 0));
      if (owners.contains(slot(ref)))
        recognized.push_back(ref);
      return;
    }
    if (count == 2 && name(target) == "operator=" && systemDecl(target)) {
      store(x);
      return;
    }
    if (external(target) ||
        (target.kind != CXCursor_FunctionDecl &&
         target.kind != CXCursor_CXXMethod) ||
        count <= 0 || count != clang_Cursor_getNumArguments(target) ||
        functionId(target).empty() || clang_Cursor_isVariadic(target) ||
        (target.kind == CXCursor_CXXMethod &&
         clang_CXXMethod_isVirtual(target)))
      return;
    Rows args;
    set<int> sources;
    for (int i = 0; i < count; ++i) {
      auto ref = argument(clang_Cursor_getArgument(x, i));
      int index = slot(ref);
      args.push_back(to_string(index));
      if (owners.contains(index)) {
        sources.insert(index);
        recognized.push_back(ref);
      }
    }
    for (int src : sources)
      forwards.push_back(obj({{"src", to_string(src)},
                              {"callee", q(functionId(target))},
                              {"args", arr(args)},
                              {"location", q(loc(x))}}));
  }

  void visit(CXCursor x, bool nested = false) {
    if (!nested && x.kind == CXCursor_CallExpr)
      call(x);
    if (x.kind == CXCursor_DeclRefExpr) {
      int src = slot(x);
      if (owners.contains(src)) {
        auto matched =
            find_if(recognized.begin(), recognized.end(),
                    [&](CXCursor r) { return clang_equalCursors(r, x); });
        if (matched != recognized.end())
          recognized.erase(matched);
        else
          unknown.push_back(
              obj({{"src", to_string(src)}, {"location", q(loc(x))}}));
      }
    }
    for (auto c : children(x))
      visit(c, nested || x.kind == CXCursor_LambdaExpr);
  }
};
} // namespace param_flow

string paramFlow(CXCursor fn) {
  param_flow::Extractor e;
  for (int i = 0; i < clang_Cursor_getNumArguments(fn); ++i) {
    auto p = clang_Cursor_getArgument(fn, i);
    e.params.push_back(p);
    auto t = clang_getCanonicalType(clang_getCursorType(p));
    if (t.kind == CXType_LValueReference || t.kind == CXType_RValueReference)
      t = clang_getCanonicalType(clang_getPointeeType(t));
    if (wrapperMode(t) == "shared_ptr")
      e.owners.insert(i);
  }
  if (e.owners.empty())
    return "null";
  e.visit(fn);
  Rows tracked;
  for (int n : e.owners)
    tracked.push_back(to_string(n));
  return obj({{"tracked", arr(tracked)},
              {"stores", arr(e.stores)},
              {"unknown", arr(e.unknown)},
              {"forwards", arr(e.forwards)}});
}

} // namespace lifegraph::project
