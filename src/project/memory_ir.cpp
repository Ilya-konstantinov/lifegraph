#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/expressions.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <map>
#include <set>

namespace lifegraph::project {
using namespace std;
// Structured IR for automatic pointer values and direct, by-value calls.
// Handle identity is declaration-based. Activation records are the
// interpreter's responsibility. Unsupported effects terminate the corresponding
// path.
namespace memory_ir {

using ctors::unwrap;

bool handle(const string &m) {
  return m == "shared" || m == "unique" || m == "raw";
}

struct Unsupported {
  CXCursor site;
  string why;
};
void need(bool valid, CXCursor site, string why = "unsupported expression") {
  if (!valid)
    throw Unsupported{site, why};
}

string dictionary(const map<string, string> &data) {
  string r = "{";
  for (const auto &[k, v] : data) {
    if (r.size() > 1)
      r += ',';
    r += q(k) + ":" + q(v);
  }
  return r + "}";
}

struct Extractor {
  string result;
  map<string, string> modes, names;
  unsigned tmp = 0;
  bool interesting = false;

  string declare(CXCursor x) {
    string key = id(x), m = mode(clang_getCursorType(x));
    need(!key.empty() && !m.empty(), x, "unsupported variable type");
    interesting |= handle(m);
    names[key] = name(x);
    modes[key] = m;
    return key;
  }
  string temp(const string &m) {
    auto key = "@temp:" + to_string(++tmp);
    modes[key] = m;
    names[key] = key;
    return key;
  }
  string local(CXCursor x) const {
    x = unwrap(x);
    if (x.kind != CXCursor_DeclRefExpr)
      return "";
    auto key = id(clang_getCursorReferenced(x));
    return modes.contains(key) ? key : "";
  }
  string receiver(CXCursor call) const {
    auto xs = children(call);
    if (xs.empty() || xs[0].kind != CXCursor_MemberRefExpr)
      return "";
    auto base = children(xs[0]);
    return base.size() == 1 ? local(base.front()) : "";
  }
  void one(Rows &out, CXCursor x, string op, string key) {
    out.push_back(obj({{"op", q(op)},
                       {"location", q(loc(x))},
                       {op == "clear" ? "dst" : "src", q(key)}}));
  }
  void transfer(Rows &out, CXCursor x, string op, string dst, string src) {
    need(!src.empty(), x, "external pointer source");
    out.push_back(obj({{"op", q(op)},
                       {"location", q(loc(x))},
                       {"dst", q(dst)},
                       {"src", q(src)}}));
  }

  // Scalar evaluation records every supported load/store through a pointer.
  // Never treat a scalar return type as evidence that a call is pure.
  void scalar(CXCursor x, Rows &out) {
    x = unwrap(x);
    auto xs = children(x);
    if (x.kind == CXCursor_IntegerLiteral ||
        x.kind == CXCursor_FloatingLiteral ||
        x.kind == CXCursor_CharacterLiteral ||
        x.kind == CXCursor_CXXBoolLiteralExpr)
      return;
    if (x.kind == CXCursor_DeclRefExpr) {
      auto key = local(x);
      need((!key.empty() && modes.at(key) == "scalar") ||
               clang_getCursorReferenced(x).kind == CXCursor_EnumConstantDecl,
           x);
      return;
    }
    if (x.kind == CXCursor_UnaryOperator && xs.size() == 1) {
      auto op = clang_getCursorUnaryOperatorKind(x);
      if (op == CXUnaryOperator_Deref) {
        auto key = local(xs[0]);
        need(!key.empty() && modes.at(key) == "raw" &&
                 mode(clang_getCursorType(x)) == "scalar",
             x);
        one(out, x, "use", key);
        return;
      }
      need((op >= CXUnaryOperator_PostInc && op <= CXUnaryOperator_PreDec) ||
               (op >= CXUnaryOperator_Plus && op <= CXUnaryOperator_LNot),
           x);
      scalar(xs[0], out);
      return;
    }
    if (x.kind == CXCursor_MemberRefExpr && xs.size() == 1 &&
        mode(clang_getCursorType(x)) == "scalar") {
      auto base = unwrap(xs.front());
      if (base.kind == CXCursor_CallExpr && name(base) == "operator->" &&
          systemDecl(clang_getCursorReferenced(base)) &&
          clang_Cursor_getNumArguments(base) == 1)
        base = clang_Cursor_getArgument(base, 0);
      auto key = local(base);
      need(!key.empty() && handle(modes.at(key)), x);
      one(out, x, "use", key);
      return;
    }
    if (x.kind == CXCursor_CallExpr && name(x) == "operator*" &&
        systemDecl(clang_getCursorReferenced(x)) &&
        clang_Cursor_getNumArguments(x) == 1 &&
        mode(clang_getCursorType(x)) == "scalar") {
      auto key = local(clang_Cursor_getArgument(x, 0));
      need(!key.empty() && handle(modes.at(key)), x);
      one(out, x, "use", key);
      return;
    }
    if (x.kind == CXCursor_BinaryOperator && xs.size() == 2) {
      auto op = clang_getCursorBinaryOperatorKind(x);
      need(op >= CXBinaryOperator_Mul && op <= CXBinaryOperator_Or, x);
      for (auto child : xs)
        scalar(child, out);
      return;
    }
    throw Unsupported{x, "unknown expression effects"};
  }

  void call(CXCursor x, string dst, Rows &out) {
    auto target = clang_getCursorReferenced(x);
    auto xs = children(x);
    int count = clang_Cursor_getNumArguments(x);
    need(target.kind == CXCursor_FunctionDecl && !external(target) &&
             !functionId(target).empty() && !clang_Cursor_isVariadic(target) &&
             count >= 0 && count == clang_Cursor_getNumArguments(target) &&
             xs.size() == static_cast<size_t>(count) + 1 &&
             unwrap(xs[0]).kind == CXCursor_DeclRefExpr &&
             clang_equalCursors(clang_getCursorReferenced(unwrap(xs[0])),
                                target),
         x, "indirect or external call");
    string ret = mode(clang_getCursorResultType(target));
    need(!ret.empty() && (dst.empty() ? !handle(ret) : modes.at(dst) == ret), x,
         "unsupported call result type");
    Rows args;
    for (int i = 0; i < count; ++i) {
      auto arg = clang_Cursor_getArgument(x, i);
      auto m = mode(clang_getCursorType(clang_Cursor_getArgument(target, i)));
      string key;
      if (handle(m)) {
        auto value = stripConstructor(arg);
        key = local(value);
        if (key.empty()) {
          // Side-effect-free conversions only. Argument order is unspecified.
          need(m == "raw" &&
                   ((value.kind == CXCursor_CallExpr && name(value) == "get") ||
                    value.kind == CXCursor_CXXNullPtrLiteralExpr),
               x, "complex argument");
          key = temp(m);
          assign(key, value, out);
        }
        need(modes.at(key) == m, x);
      } else {
        need(m == "scalar", x, "reference or unknown parameter type");
        scalar(arg, out);
      }
      args.push_back(q(key));
    }
    out.push_back(obj({{"op", q("call")},
                       {"location", q(loc(x))},
                       {"callee", q(functionId(target))},
                       {"args", arr(args)},
                       {"dst", q(dst)}}));
  }

  void assign(string dst, CXCursor x, Rows &out) {
    string m = modes.at(dst);
    x = stripConstructor(x);
    auto target = clang_getCursorReferenced(x);
    if (x.kind == CXCursor_CXXNullPtrLiteralExpr ||
        (x.kind == CXCursor_InitListExpr && children(x).empty()) ||
        (x.kind == CXCursor_CallExpr && target.kind == CXCursor_Constructor &&
         systemDecl(target) && clang_Cursor_getNumArguments(x) == 0)) {
      one(out, x, "clear", dst);
      return;
    }
    if (auto src = local(x); !src.empty()) {
      need(modes.at(src) == m, x);
      transfer(out, x, m == "unique" ? "move" : "copy", dst, src);
      return;
    }
    if (x.kind == CXCursor_CXXNewExpr) {
      auto tokens = lifegraph::tokens(x);
      need(m == "raw" && tokens.size() > 1 && tokens.front() == "new" &&
               tokens[1] != "(",
           x);
      auto pointee =
          clang_getPointeeType(clang_getCanonicalType(clang_getCursorType(x)));
      need(clang_isPODType(pointee), x,
           "unknown constructor or destructor effects");
      for (auto &t : tokens)
        need(t != "[" && t != "]", x, "array");
      for (auto child : children(x)) {
        if (typePart(child))
          continue;
        if (child.kind == CXCursor_CallExpr &&
            clang_getCursorReferenced(child).kind == CXCursor_Constructor &&
            clang_Cursor_getNumArguments(child) == 0 && children(child).empty())
          continue;
        if (child.kind == CXCursor_InitListExpr) {
          for (auto part : children(child))
            scalar(part, out);
        } else
          scalar(child, out);
      }
    } else {
      need(x.kind == CXCursor_CallExpr, x);
      int n = clang_Cursor_getNumArguments(x);
      if (isMove(x)) {
        auto src = local(clang_Cursor_getArgument(x, 0));
        need(!src.empty() && modes.at(src) == m && src != dst, x);
        transfer(out, x, m == "raw" ? "copy" : "move", dst, src);
        return;
      }
      if (name(target) == "get" && n == 0 && systemDecl(target)) {
        auto src = receiver(x);
        need(!src.empty() && m == "raw" &&
                 (modes.at(src) == "shared" || modes.at(src) == "unique"),
             x);
        transfer(out, x, "borrow", dst, src);
        return;
      }
      if (!(systemDecl(target) && qualified(target).starts_with("std::") &&
            ((name(target) == "make_shared" && m == "shared") ||
             (name(target) == "make_unique" && m == "unique")))) {
        call(x, dst, out);
        return;
      }
      auto element = clang_Type_getTemplateArgumentAsType(
          clang_getCanonicalType(clang_getCursorType(x)), 0);
      need(element.kind != CXType_Invalid && clang_isPODType(element), x,
           "unknown constructor or destructor effects");
      for (int i = 0; i < n; ++i)
        scalar(clang_Cursor_getArgument(x, i), out);
    }
    out.push_back(obj({{"op", q("alloc")},
                       {"location", q(loc(x))},
                       {"dst", q(dst)},
                       {"mode", q(m)}}));
  }

  void condition(CXCursor x, Rows &out, string &test, bool &polarity) {
    x = unwrap(x);
    auto xs = children(x);
    if (x.kind == CXCursor_UnaryOperator &&
        clang_getCursorUnaryOperatorKind(x) == CXUnaryOperator_LNot &&
        xs.size() == 1) {
      polarity = !polarity;
      condition(xs.front(), out, test, polarity);
      return;
    }
    if (x.kind == CXCursor_BinaryOperator && xs.size() == 2 &&
        (clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_EQ ||
         clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_NE)) {
      for (int i = 0; i < 2; ++i)
        if (unwrap(xs[i]).kind == CXCursor_CXXNullPtrLiteralExpr) {
          if (clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_EQ)
            polarity = !polarity;
          condition(xs[1 - i], out, test, polarity);
          return;
        }
    }
    auto key = local(x);
    if (x.kind == CXCursor_CallExpr && name(x) == "operator bool" &&
        systemDecl(clang_getCursorReferenced(x)))
      key = receiver(x);
    if (!key.empty() && handle(modes.at(key)))
      test = key;
    else
      scalar(x, out);
  }

  void statement(CXCursor x, Rows &out, Rows &scope) {
    x = unwrap(x);
    auto xs = children(x);
    if (x.kind == CXCursor_NullStmt)
      return;
    if (x.kind == CXCursor_CompoundStmt) {
      block(x, out);
      return;
    }
    if (x.kind == CXCursor_DeclStmt) {
      for (auto v : xs) {
        need(v.kind == CXCursor_VarDecl &&
                 clang_Cursor_hasVarDeclGlobalStorage(v) == 0,
             v);
        auto dst = declare(v);
        auto init = clang_Cursor_getVarDeclInitializer(v);
        if (handle(modes.at(dst))) {
          scope.push_back(dst);
          if (!clang_Cursor_isNull(init))
            assign(dst, init, out);
        } else if (!clang_Cursor_isNull(init))
          scalar(init, out);
      }
      return;
    }
    if (x.kind == CXCursor_IfStmt) {
      need((xs.size() == 2 || xs.size() == 3) &&
               clang_isExpression(xs.front().kind),
           x, "complex condition");
      string test;
      bool polarity = true;
      condition(xs[0], out, test, polarity);
      Rows yes, no;
      block(xs[1], yes);
      if (xs.size() == 3)
        block(xs[2], no);
      out.push_back(obj({{"op", q("if")},
                         {"location", q(loc(x))},
                         {"test", q(test)},
                         {"polarity", polarity ? "true" : "false"},
                         {"then", arr(yes)},
                         {"else", arr(no)}}));
      return;
    }
    if (x.kind == CXCursor_ReturnStmt) {
      string src;
      if (handle(result)) {
        need(xs.size() == 1, x);
        src = local(stripConstructor(xs.front()));
        if (src.empty()) {
          src = temp(result);
          assign(src, xs.front(), out);
        }
        need(modes.at(src) == result, x);
      } else if (xs.size() == 1) {
        auto expr = unwrap(xs[0]);
        if (expr.kind == CXCursor_CallExpr &&
            clang_getCursorReferenced(expr).kind == CXCursor_FunctionDecl)
          call(expr, "", out);
        else
          scalar(expr, out);
      }
      one(out, x, "return", src);
      return;
    }
    if (x.kind == CXCursor_CXXDeleteExpr && xs.size() == 1) {
      auto src = local(xs[0]);
      need(!src.empty() && modes.at(src) == "raw" &&
               tokens(x) == Rows{"delete", names.at(src)},
           x);
      one(out, x, "free", src);
      return;
    }
    if (x.kind == CXCursor_BinaryOperator && xs.size() == 2 &&
        clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_Assign) {
      auto dst = local(xs[0]);
      if (!dst.empty() && handle(modes.at(dst)))
        assign(dst, xs[1], out);
      else {
        scalar(xs[1], out);
        scalar(xs[0], out);
      }
      return;
    }
    if (x.kind == CXCursor_CallExpr) {
      auto target = clang_getCursorReferenced(x);
      if (name(target) == "reset" && systemDecl(target) &&
          clang_Cursor_getNumArguments(x) == 0) {
        auto dst = receiver(x);
        need(!dst.empty() &&
                 (modes.at(dst) == "shared" || modes.at(dst) == "unique"),
             x);
        one(out, x, "clear", dst);
        return;
      }
      if (name(target) == "operator=" && systemDecl(target) &&
          clang_Cursor_getNumArguments(x) == 2) {
        auto dst = local(clang_Cursor_getArgument(x, 0));
        need(!dst.empty() && handle(modes.at(dst)), x);
        assign(dst, clang_Cursor_getArgument(x, 1), out);
        return;
      }
      call(x, "", out);
      return;
    }
    if (clang_isExpression(x.kind)) {
      scalar(x, out);
      return;
    }
    throw Unsupported{x, "unsupported control flow"};
  }

  void block(CXCursor x, Rows &out, bool top = false) {
    Rows scope;
    try {
      if (x.kind == CXCursor_CompoundStmt) {
        for (auto stmt : children(x))
          statement(stmt, out, scope);
      } else
        statement(x, out, scope);
      if (!top)
        for (auto it = scope.rbegin(); it != scope.rend(); ++it)
          one(out, x, "clear", *it);
    } catch (const Unsupported &err) {
      out.push_back(obj({{"op", q("unknown")},
                         {"location", q(loc(err.site))},
                         {"reason", q(err.why)}}));
    }
  }
};
} // namespace memory_ir

// Collect potential escapes independently of path coverage. In particular a
// method named push_back on a user-defined class is not a storage contract.
Rows memorySinks(CXCursor fn) {
  Rows sinks;
  walk(fn, [&](CXCursor x) {
    if (x.kind != CXCursor_CallExpr || clang_Cursor_getNumArguments(x) != 1)
      return;
    auto method = clang_getCursorReferenced(x);
    if (method.kind != CXCursor_CXXMethod || clang_CXXMethod_isStatic(method))
      return;
    auto arg = stripConstructor(clang_Cursor_getArgument(x, 0));
    bool moved = isMove(arg);
    if (moved)
      arg = ctors::unwrap(clang_Cursor_getArgument(arg, 0));
    if (arg.kind != CXCursor_DeclRefExpr)
      return;
    auto v = clang_getCursorReferenced(arg);
    if (v.kind != CXCursor_VarDecl ||
        clang_Cursor_hasVarDeclGlobalStorage(v) != 0)
      return;
    auto mode = memory_ir::mode(clang_getCursorType(v));
    if (mode != "shared" && mode != "unique")
      return;
    auto xs = children(x);
    if (xs.empty() || xs[0].kind != CXCursor_MemberRefExpr)
      return;
    auto bases = children(xs[0]);
    if (bases.size() != 1)
      return;
    auto field = clang_getCursorReferenced(ctors::unwrap(bases[0]));
    if (field.kind != CXCursor_FieldDecl)
      return;
    auto t = clang_getCanonicalType(clang_getCursorType(field));
    auto cls = clang_getTypeDeclaration(t);
    if (clang_Type_getNumTemplateArguments(t) < 1)
      return;
    static const set<string> known = {
        "set",    "multiset", "unordered_set", "unordered_multiset",
        "vector", "deque",    "list"};
    auto op = name(method);
    bool container =
        known.contains(name(cls)) && systemDecl(cls) &&
        qualified(cls).starts_with("std::") &&
        (op == "insert" || op == "push_back" || op == "emplace_back") &&
        clang_equalTypes(
            clang_getCanonicalType(clang_Type_getTemplateArgumentAsType(t, 0)),
            clang_getCanonicalType(clang_getCursorType(v)));
    sinks.push_back(obj(
        {{"source", q(name(v))},
         {"id", q(id(v))},
         {"mode", q(mode)},
         {"field", q(name(field))},
         {"target", q(id(field))},
         {"method", q(op)},
         {"location", q(loc(x))},
         {"move", moved ? "true" : "false"},
         {"flow", container && mode == "shared" && !moved && op == "push_back"
                      ? owner_flow::projectOwner(v, x, fn)
                      : "null"},
         {"effect", q(container ? "possible_retention" : "unknown")}}));
  });
  return sinks;
}

string memoryIR(CXCursor fn) {
  using namespace memory_ir;
  if ((fn.kind != CXCursor_FunctionDecl && fn.kind != CXCursor_CXXMethod) ||
      clang_Cursor_isVariadic(fn))
    return "null";
  auto sinks = memorySinks(fn);
  auto unsupported = [&](string why) {
    if (sinks.empty())
      return string("null");
    return obj({{"params", "[]"},
                {"modes", "{}"},
                {"names", "{}"},
                {"result", q("unknown")},
                {"sinks", arr(sinks)},
                {"body", arr({obj({{"op", q("unknown")},
                                   {"reason", q(why)},
                                   {"location", q(loc(fn))}})})}});
  };
  Extractor e;
  e.result = mode(clang_getCursorResultType(fn));
  if (e.result.empty())
    return unsupported("unsupported return type");
  Rows params, body;
  try {
    for (int i = 0; i < clang_Cursor_getNumArguments(fn); ++i)
      params.push_back(q(e.declare(clang_Cursor_getArgument(fn, i))));
  } catch (const Unsupported &err) {
    return unsupported(err.why);
  }
  for (auto x : children(fn))
    if (x.kind == CXCursor_CompoundStmt) {
      e.block(x, body, true);
      if (!e.interesting && !handle(e.result) && sinks.empty())
        return "null";
      return obj({{"params", arr(params)},
                  {"modes", dictionary(e.modes)},
                  {"names", dictionary(e.names)},
                  {"result", q(e.result)},
                  {"sinks", arr(sinks)},
                  {"body", arr(body)}});
    }
  return "null";
}

} // namespace lifegraph::project
