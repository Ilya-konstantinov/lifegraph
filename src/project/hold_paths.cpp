#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <map>
#include <set>

namespace lifegraph::project {
using namespace std;
// Parse all arms, including unreachable code.
// A path index is one valuation of the immutable bool parameters.
namespace hold_paths {
struct Unsupported {};
void require(bool ok) {
  if (!ok)
    throw Unsupported{};
}

struct Parser {
  CXType pointer{};
  map<string, CXCursor> pointers;
  map<string, unsigned> flags;
  set<string> names;
  vector<Rows> paths;
  using Active = vector<unsigned>;

  static bool typePart(CXCursor x) {
    return x.kind == CXCursor_TypeRef || x.kind == CXCursor_NamespaceRef;
  }

  static void plainParameter(CXCursor p) {
    for (auto child : children(p))
      require(
          typePart(child)); // no default argument, attributes or expressions
  }

  string receiver(CXCursor expr) const {
    auto x = ctors::unwrap(expr);
    auto n = name(x);
    require(x.kind == CXCursor_DeclRefExpr && pointers.contains(n) &&
            clang_equalCursors(clang_getCursorReferenced(x), pointers.at(n)));
    return n;
  }

  string alias(CXCursor stmt) {
    auto vars = children(stmt);
    require(vars.size() == 1 && vars[0].kind == CXCursor_VarDecl);
    auto var = vars.front();
    auto n = name(var);
    require(identifier(n) && names.insert(n).second &&
            clang_Cursor_hasVarDeclGlobalStorage(var) == 0 &&
            clang_equalTypes(pointer,
                             clang_getCanonicalType(clang_getCursorType(var))));
    string src;
    for (auto x : children(var)) {
      if (typePart(x))
        continue;
      require(src.empty() && clang_isExpression(x.kind));
      src = receiver(x);
    }
    require(!src.empty());
    pointers.emplace(n, var);
    return obj({{"alias", q(n)}, {"source", q(src)}});
  }

  string call(CXCursor x) const {
    auto decl = clang_getCursorReferenced(x);
    auto xs = children(x);
    bool helper = decl.kind == CXCursor_FunctionDecl;
    require((helper || decl.kind == CXCursor_CXXMethod) && !id(decl).empty() &&
            identifier(name(decl)) && !clang_Cursor_isVariadic(decl) &&
            clang_Cursor_isNull(clang_getSpecializedCursorTemplate(decl)) &&
            clang_Cursor_getNumArguments(decl) == int(helper) &&
            clang_Cursor_getNumArguments(x) == int(helper) &&
            xs.size() == (helper ? 2u : 1u));
    auto result = clang_getCanonicalType(clang_getCursorResultType(decl)).kind;
    auto site = x;
    string recv;
    if (helper) {
      auto ref = ctors::unwrap(xs.front());
      require(ref.kind == CXCursor_DeclRefExpr &&
              clang_equalCursors(clang_getCursorReferenced(ref), decl) &&
              result == CXType_Void);
      auto param = clang_Cursor_getArgument(decl, 0);
      plainParameter(param);
      require(clang_equalTypes(
          pointer, clang_getCanonicalType(clang_getCursorType(param))));
      recv = receiver(xs.back());
    } else {
      site = xs.front();
      require(site.kind == CXCursor_MemberRefExpr &&
              !clang_CXXMethod_isVirtual(decl) &&
              !clang_CXXMethod_isStatic(decl) &&
              !clang_CXXMethod_isDeleted(decl) &&
              (result == CXType_Void || result == CXType_Enum ||
               result == CXType_Pointer ||
               (result >= CXType_Bool && result <= CXType_LongDouble)));
      auto base = children(site);
      require(base.size() == 1);
      recv = receiver(base.front());
    }
    unsigned offset = 0;
    clang_getExpansionLocation(clang_getCursorLocation(site), nullptr, nullptr,
                               nullptr, &offset);
    auto event = obj({{"callee", q(qualified(decl))},
                      {"usr", q(id(decl))},
                      {"location", q(loc(site))},
                      {"receiver", q(recv)},
                      {"offset", to_string(offset)}});
    if (helper)
      event.insert(event.size() - 1, ",\"helper\":true");
    return event;
  }

  void parse(CXCursor x, Active &active, unsigned depth = 0) {
    require(depth < 64);
    if (x.kind == CXCursor_CompoundStmt) {
      for (auto c : children(x))
        parse(c, active, depth + 1);
    } else if (x.kind == CXCursor_ReturnStmt && children(x).empty()) {
      active.clear();
    } else if (x.kind == CXCursor_IfStmt) {
      auto xs = children(x);
      require(xs.size() == 2 || xs.size() == 3);
      auto test = ctors::unwrap(xs[0]);
      bool negated = test.kind == CXCursor_UnaryOperator;
      if (negated) {
        auto parts = children(test);
        require(clang_getCursorUnaryOperatorKind(test) ==
                    CXUnaryOperator_LNot &&
                parts.size() == 1);
        test = ctors::unwrap(parts[0]);
      }
      auto key = id(clang_getCursorReferenced(test));
      require(test.kind == CXCursor_DeclRefExpr && flags.contains(key));
      Active yes, no;
      for (unsigned i : active)
        ((bool(i & flags.at(key)) != negated) ? yes : no).push_back(i);
      parse(xs[1], yes, depth + 1);
      if (xs.size() == 3)
        parse(xs[2], no, depth + 1);
      active = std::move(yes);
      active.insert(active.end(), no.begin(), no.end());
    } else {
      require(x.kind == CXCursor_DeclStmt || x.kind == CXCursor_CallExpr);
      auto event = x.kind == CXCursor_DeclStmt ? alias(x) : call(x);
      for (unsigned i : active)
        paths[i].push_back(event);
    }
  }

  string run(CXCursor fn) {
    require(fn.kind == CXCursor_FunctionDecl && !clang_Cursor_isVariadic(fn) &&
            clang_Cursor_isNull(clang_getSpecializedCursorTemplate(fn)) &&
            clang_getCursorResultType(fn).kind == CXType_Void);
    CXCursor body = clang_getNullCursor();
    for (auto c : children(fn)) {
      if (c.kind == CXCursor_CompoundStmt) {
        require(clang_Cursor_isNull(body));
        body = c;
        continue;
      }
      auto n = name(c);
      require(c.kind == CXCursor_ParmDecl && identifier(n) &&
              names.insert(n).second);
      plainParameter(c);
      auto t = clang_getCanonicalType(clang_getCursorType(c));
      require(!clang_isVolatileQualifiedType(t));
      if (t.kind == CXType_Bool) {
        require(flags.size() < 6 && !id(c).empty());
        flags.emplace(id(c), 1u << flags.size());
      } else {
        require(t.kind == CXType_Pointer && pointers.empty() &&
                clang_getPointeeType(t).kind == CXType_Record &&
                !clang_isVolatileQualifiedType(clang_getPointeeType(t)));
        pointer = t;
        pointers.emplace(n, c);
      }
    }
    require(!clang_Cursor_isNull(body) && pointers.size() == 1);
    Active active;
    paths.resize(1u << flags.size());
    for (unsigned i = 0; i < paths.size(); ++i)
      active.push_back(i);
    parse(body, active);
    Rows result;
    for (auto &path : paths)
      result.push_back(arr(path));
    return arr(result);
  }
};
} // namespace hold_paths

string holdPaths(CXCursor fn) {
  try {
    return hold_paths::Parser{}.run(fn);
  } catch (const hold_paths::Unsupported &) {
    return "null";
  }
}

} // namespace lifegraph::project
