#include "lifegraph/analysis/extract.hpp"
#include "lifegraph/analysis/flow.hpp"
#include <algorithm>
#include <iostream>

namespace lifegraph::proof {
using namespace std;
// Translate a closed, synchronous subset of C++ to traces. Parse every arm
// before emitting anything, even an arm made unreachable by a repeated flag.
using ctors::unwrap;
using flow::stop;

unsigned line(CXCursor x) {
  unsigned n = 0;
  clang_getExpansionLocation(clang_getCursorLocation(x), nullptr, &n, nullptr,
                             nullptr);
  if (!n)
    stop(x, "missing source line");
  return n;
}
struct Step {
  string op;
  int condition = -1;
  bool negated = false;
  vector<Step> yes, no;
  explicit Step(string op) : op(std::move(op)) {}
};

struct Extractor {
  CXCursor root;
  CXCursor local = clang_getNullCursor();
  CXType pointer{};
  string pointee;
  vector<string> slots, flags;
  map<string, unsigned> indices;
  ostream &out;
  Extractor(CXCursor root, ostream &out) : root(root), out(out) {}

  void schema() {
    if (root.kind != CXCursor_StructDecl)
      stop(root, "expected a struct");
    for (auto c : children(root)) {
      if (c.kind != CXCursor_FieldDecl || !identifier(name(c)))
        stop(c, "expected a simple field with an ASCII name");
      auto f = field(c);
      auto t = clang_getCanonicalType(clang_getCursorType(c));
      if (f.mode != "shared_ptr" || !systemDecl(clang_getTypeDeclaration(t)) ||
          f.record.kind != CXCursor_StructDecl ||
          clang_isConstQualifiedType(t) || clang_isVolatileQualifiedType(t))
        stop(c, "expected std::shared_ptr<T> for a simple struct T");
      for (auto x : children(c))
        if (x.kind != CXCursor_TypeRef && x.kind != CXCursor_TemplateRef &&
            x.kind != CXCursor_NamespaceRef)
          stop(x, "field initializer or attribute");
      if (slots.empty()) {
        pointer = t;
        pointee = f.key;
        for (auto m : children(f.record)) {
          if (m.kind != CXCursor_FieldDecl || clang_Cursor_isBitField(m) ||
              clang_getCanonicalType(clang_getCursorType(m)).kind !=
                  CXType_Int ||
              clang_isVolatileQualifiedType(clang_getCursorType(m)))
            stop(m, "all fields of T must have type int");
          for (auto init : children(m))
            if (init.kind != CXCursor_IntegerLiteral)
              stop(init, "T only supports integer literal initializers");
        }
      } else if (!clang_equalTypes(pointer, t))
        stop(c, "all fields must have the same type");
      slots.push_back(name(c));
    }
    if (slots.empty())
      stop(root, "no fields");
  }

  void declare(CXCursor stmt) {
    auto vars = children(stmt);
    if (stmt.kind != CXCursor_DeclStmt || vars.size() != 1 ||
        vars[0].kind != CXCursor_VarDecl)
      stop(stmt, "expected one local object");
    local = vars[0];
    auto t = clang_getCanonicalType(clang_getCursorType(local));
    if (t.kind != CXType_Record ||
        id(clang_getTypeDeclaration(t)) != id(root) ||
        clang_Cursor_hasVarDeclGlobalStorage(local) != 0 ||
        clang_isConstQualifiedType(t) || clang_isVolatileQualifiedType(t))
      stop(local, "expected an automatic object of the specified type");
    bool fresh = false;
    for (auto x : children(local)) {
      if (x.kind == CXCursor_TypeRef || x.kind == CXCursor_NamespaceRef)
        continue;
      if (fresh || x.kind != CXCursor_CallExpr ||
          clang_getCursorReferenced(x).kind != CXCursor_Constructor ||
          clang_Cursor_getNumArguments(x) != 0 || !children(x).empty())
        stop(x, "the local object must be constructed with no arguments");
      fresh = true;
    }
    if (!fresh)
      stop(local, "unknown initializer");
  }

  string slot(CXCursor x) const {
    x = unwrap(x);
    auto decl = clang_getCursorReferenced(x);
    auto xs = children(x);
    if (x.kind != CXCursor_MemberRefExpr || decl.kind != CXCursor_FieldDecl ||
        id(clang_getCursorSemanticParent(decl)) != id(root) || xs.size() != 1)
      stop(x, "expected direct field access");
    auto base = unwrap(xs.front());
    if (base.kind != CXCursor_DeclRefExpr ||
        !clang_equalCursors(clang_getCursorReferenced(base), local))
      stop(base, "wrong local object");
    return name(decl);
  }

  pair<string, CXCursor> assignment(CXCursor x) const {
    x = unwrap(x);
    if (x.kind != CXCursor_CallExpr || name(x) != "operator=" ||
        clang_Cursor_getNumArguments(x) != 2 ||
        !systemDecl(clang_getCursorReferenced(x)))
      stop(x, "expected direct assignment of std::shared_ptr");
    return {slot(clang_Cursor_getArgument(x, 0)),
            unwrap(clang_Cursor_getArgument(x, 1))};
  }

  string allocation(CXCursor stmt) const {
    auto [dst, rhs] = assignment(stmt);
    auto callee = clang_getCursorReferenced(rhs);
    if (rhs.kind != CXCursor_CallExpr || name(rhs) != "make_shared" ||
        !qualified(callee).starts_with("std::") || !systemDecl(callee) ||
        clang_Cursor_getNumArguments(rhs) != 0 ||
        !clang_equalTypes(pointer,
                          clang_getCanonicalType(clang_getCursorType(rhs))))
      stop(rhs, "the first assignment must use std::make_shared<T>()");
    return dst;
  }

  Step parse(CXCursor node) const {
    auto x = unwrap(node);
    auto xs = children(x);
    auto at = " " + to_string(line(x));
    if (x.kind == CXCursor_CompoundStmt) {
      Step block("block");
      for (auto child : xs)
        block.yes.push_back(parse(child));
      return block;
    }
    if (x.kind == CXCursor_IfStmt && (xs.size() == 2 || xs.size() == 3)) {
      Step branch("if");
      auto test = unwrap(xs.front());
      if (test.kind == CXCursor_UnaryOperator &&
          clang_getCursorUnaryOperatorKind(test) == CXUnaryOperator_LNot &&
          children(test).size() == 1) {
        branch.negated = true;
        test = unwrap(children(test).front());
      }
      auto key = id(clang_getCursorReferenced(test));
      if (test.kind != CXCursor_DeclRefExpr || !indices.contains(key))
        stop(test, "the condition must be a bool parameter or its negation");
      branch.condition = indices.at(key);
      branch.yes.push_back(parse(xs[1]));
      if (xs.size() == 3)
        branch.no.push_back(parse(xs[2]));
      return branch;
    }
    if (x.kind == CXCursor_ReturnStmt && xs.empty())
      return Step("return");
    if (x.kind == CXCursor_CallExpr && name(x) == "operator=") {
      auto [dst, rhs] = assignment(x);
      return Step("copy " + dst + " " + slot(rhs) + at);
    }
    if (x.kind == CXCursor_CallExpr && name(x) == "reset" &&
        clang_Cursor_getNumArguments(x) == 0 &&
        systemDecl(clang_getCursorReferenced(x)) && xs.size() == 1 &&
        xs.front().kind == CXCursor_MemberRefExpr) {
      auto base = children(xs.front());
      if (base.size() == 1)
        return Step("clear " + slot(base.front()) + at);
    }
    if (x.kind == CXCursor_CStyleCastExpr &&
        clang_getCursorType(x).kind == CXType_Void && xs.size() == 1) {
      auto member = unwrap(xs.front());
      auto decl = clang_getCursorReferenced(member);
      auto base = children(member);
      if (member.kind == CXCursor_MemberRefExpr &&
          decl.kind == CXCursor_FieldDecl &&
          id(clang_getCursorSemanticParent(decl)) == pointee &&
          base.size() == 1) {
        auto arrow = unwrap(base.front());
        if (arrow.kind == CXCursor_CallExpr && name(arrow) == "operator->" &&
            systemDecl(clang_getCursorReferenced(arrow)) &&
            clang_Cursor_getNumArguments(arrow) == 1)
          return Step("use " + slot(clang_Cursor_getArgument(arrow, 0)) + at);
      }
    }
    stop(x,
         "unsupported operation " + str(clang_getCursorKindSpelling(x.kind)));
  }

  // A return exits nested blocks as well. The caller still emits all implicit
  // clears in reverse declaration order, independent of the allocation slot.
  bool emit(const vector<Step> &steps, unsigned bits) {
    for (auto &step : steps) {
      if (step.op == "return")
        return false;
      if (step.op == "block" || step.op == "if") {
        bool take = step.op == "block" ||
                    (bool(bits & (1u << step.condition)) != step.negated);
        if (!emit(take ? step.yes : step.no, bits))
          return false;
      } else
        out << step.op << '\n';
    }
    return true;
  }

  void run(CXCursor fn, string candidate) {
    schema();
    if (fn.kind != CXCursor_FunctionDecl || clang_Cursor_isVariadic(fn) ||
        clang_getCursorResultType(fn).kind != CXType_Void)
      stop(fn, "expected a free function returning void");
    CXCursor body = clang_getNullCursor();
    for (auto c : children(fn)) {
      if (c.kind == CXCursor_CompoundStmt) {
        body = c;
        continue;
      }
      auto t = clang_getCanonicalType(clang_getCursorType(c));
      if (c.kind != CXCursor_ParmDecl || t.kind != CXType_Bool ||
          clang_isVolatileQualifiedType(t) || !identifier(name(c)) ||
          flags.size() >= 6 || !children(c).empty())
        stop(c, "expected up to six named parameters of type bool");
      indices[id(c)] = flags.size();
      flags.push_back(name(c));
    }
    if (clang_Cursor_isNull(body))
      stop(fn, "missing function body");
    auto stmts = children(body);
    if (stmts.size() < 2)
      stop(fn, "missing local object or allocation");
    declare(stmts[0]);
    auto owner = allocation(stmts[1]);
    if (candidate.starts_with(name(local) + "."))
      candidate.erase(0, name(local).size() + 1);
    if (find(slots.begin(), slots.end(), candidate) == slots.end())
      stop(fn, "the candidate is not a field of the object");
    vector<Step> steps;
    for (size_t i = 2; i < stmts.size(); ++i)
      steps.push_back(parse(stmts[i]));

    out << "slots " << owner;
    for (auto &s : slots)
      if (s != owner)
        out << " " << s;
    out << '\n';
    for (unsigned bits = 0; bits < (1u << flags.size()); ++bits) {
      out << "path ";
      if (flags.empty())
        out << "-";
      for (size_t i = 0; i < flags.size(); ++i)
        out << (i ? "," : "") << flags[i] << "=" << ((bits >> i) & 1u);
      out << '\n';
      emit(steps, bits);
      for (auto slot = slots.rbegin(); slot != slots.rend(); ++slot)
        out << "clear " << *slot << " 0\n";
    }
  }
};

void trace(CXCursor root, CXCursor fn, const string &candidate, ostream &out) {
  Extractor(root, out).run(fn, candidate);
}
int extract(CXCursor scope, CXCursor root, string wanted, string candidate) {
  vector<CXCursor> found;
  flow::lookup(scope, wanted, found);
  if (found.size() != 1) {
    cerr << "[UNKNOWN] Expected one definition of function " << wanted << '\n';
    return 3;
  }
  try {
    trace(root, found.front(), candidate, cout);
    return 0;
  } catch (const flow::Unsupported &e) {
    cerr << "[UNKNOWN] " << e.why << '\n';
    return 3;
  }
}

} // namespace lifegraph::proof
