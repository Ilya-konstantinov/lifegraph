#include "lifegraph/analysis/flow.hpp"
#include <algorithm>
#include <iostream>

namespace lifegraph::flow {
using namespace std;
// Forward interpreter for a deliberately small, structured subset of C++.
// Keep correlated paths separate through joins. Unsupported constructs stop
// the analysis rather than silently preserving a stale binding.
using ctors::unwrap;
using Values = map<string, string>;
struct State {
  Values cells;
  map<string, bool> flags;
  string path;
};
using Paths = vector<State>;
[[noreturn]] void stop(CXCursor x, string why) {
  throw Unsupported{where(x) + " · " + why};
}
string show(const set<string> &values) {
  string out;
  for (auto &x : values)
    out += (out.empty() ? "" : ", ") + x;
  return "{" + out + "}";
}
void lookup(CXCursor scope, const string &wanted, vector<CXCursor> &found) {
  for (auto c : children(scope)) {
    if (clang_Location_isInSystemHeader(clang_getCursorLocation(c)))
      continue;
    if ((c.kind == CXCursor_FunctionDecl || c.kind == CXCursor_CXXMethod) &&
        clang_isCursorDefinition(c) && qualified(c) == wanted)
      found.push_back(c);
    if (c.kind == CXCursor_Namespace || c.kind == CXCursor_LinkageSpec ||
        c.kind == CXCursor_StructDecl || c.kind == CXCursor_ClassDecl)
      lookup(c, wanted, found);
  }
}
struct Interpreter {
  CXCursor root;
  const ctors::Index &index;
  ctors::Result links;
  map<string, string> locals;
  set<string> strong, raw, objects;
  Paths exits;
  bool method = false;
  unsigned forks = 0;
  unsigned scopes = 0;
  unsigned allocation = 0;
  Interpreter(CXCursor root, const ctors::Index &index)
      : root(root), index(index), links(ctors::instantiate(root, index)) {}

  // this in a method is not necessarily fresh. Only seed constructor facts
  // for a newly constructed automatic object, never for a method receiver.
  void track(const string &base, Paths &paths, bool fresh) {
    if (!objects.insert(base).second)
      throw Unsupported{"duplicate object name " + base};
    auto add = [&](const Field &f, string path, string value) {
      if (f.mode == "shared_ptr")
        strong.insert(path);
      else if (clang_getCanonicalType(clang_getCursorType(f.cursor)).kind ==
               CXType_Pointer)
        raw.insert(path);
      else
        return;
      for (auto &s : paths)
        s.cells[path] = value;
    };
    for (auto &f : fields(root)) {
      auto outer = base + "." + name(f.cursor);
      add(f, outer, "?");
      if (f.mode != "value" || clang_Cursor_isNull(f.record) ||
          clang_Location_isInSystemHeader(clang_getCursorLocation(f.record)))
        continue;
      for (auto &dep : fields(f.record)) {
        string value = "?";
        auto key = make_pair(id(f.cursor), id(dep.cursor));
        auto it = links.known.find(key);
        if (fresh && !links.unresolved.contains(key) &&
            it != links.known.end() && it->second.size() == 1 &&
            !index.localWrites.contains(key.second) && dep.mode == "raw/ref")
          value = base + "." + it->second.begin()->first;
        add(dep, outer + "." + name(dep.cursor), value);
      }
    }
  }

  string path(CXCursor x) const {
    x = unwrap(x);
    if (x.kind == CXCursor_DeclRefExpr) {
      auto it = locals.find(id(clang_getCursorReferenced(x)));
      return it == locals.end() ? "" : it->second;
    }
    if (x.kind == CXCursor_CXXThisExpr && method)
      return "this";
    if (x.kind != CXCursor_MemberRefExpr ||
        clang_getCursorReferenced(x).kind != CXCursor_FieldDecl)
      return {};
    auto b = children(x);
    string parent;
    if (b.empty() && method)
      parent = "this";
    if (b.size() == 1)
      parent = path(b.front());
    return parent.empty() ? "" : parent + "." + name(x);
  }

  string receiver(CXCursor x) const {
    auto operands = children(x);
    if (operands.empty() || operands.front().kind != CXCursor_MemberRefExpr)
      return {};
    auto base = children(operands.front());
    return base.size() == 1 ? path(base.front()) : "";
  }
  string value(CXCursor x, const State &s) const {
    x = unwrap(x);
    if (x.kind == CXCursor_CXXNullPtrLiteralExpr)
      return "nullptr";
    if (x.kind == CXCursor_UnaryOperator &&
        clang_getCursorUnaryOperatorKind(x) == CXUnaryOperator_AddrOf) {
      auto arg = children(x);
      if (arg.size() == 1) {
        auto p = path(arg.front());
        if (!p.empty() && clang_getCanonicalType(
                              clang_getCursorType(clang_getCursorReferenced(
                                  unwrap(arg.front()))))
                                  .kind != CXType_LValueReference)
          return p;
      }
    }
    auto p = path(x);
    if (x.kind == CXCursor_CallExpr && name(x) == "get" &&
        strong.contains(receiver(x)))
      p = receiver(x);
    if (!p.empty() && s.cells.contains(p))
      return s.cells.at(p);
    if (x.kind == CXCursor_DeclRefExpr)
      return "?";
    stop(x, "unsupported expression");
  }

  // -1 means the comparison depends on data outside the model.
  int compare(CXCursor x, const State &s) const {
    x = unwrap(x);
    if (x.kind != CXCursor_BinaryOperator)
      return -1;
    auto op = clang_getCursorBinaryOperatorKind(x);
    if (op != CXBinaryOperator_EQ && op != CXBinaryOperator_NE)
      return -1;
    auto args = children(x);
    if (args.size() != 2)
      return -1;
    auto a = value(args[0], s), b = value(args[1], s);
    if (a == "?" || b == "?")
      return -1;
    return (a == b) == (op == CXBinaryOperator_EQ);
  }
  void assign(CXCursor stmt, const string &dst, CXCursor rhs, Paths &paths,
              bool reset = false) {
    if (!raw.contains(dst) && !strong.contains(dst))
      stop(stmt, "unknown write target");
    set<string> now, drops, sole;
    auto x = unwrap(rhs);
    string moved;
    bool factory = false;
    if (!reset && strong.contains(dst) && x.kind == CXCursor_CallExpr &&
        qualified(clang_getCursorReferenced(x)).starts_with("std::")) {
      if (name(x) == "move" && clang_Cursor_getNumArguments(x) == 1) {
        moved = path(clang_Cursor_getArgument(x, 0));
        if (!strong.contains(moved))
          stop(x, "unknown source for std::move");
      }
      factory =
          name(x) == "make_shared" && clang_Cursor_getNumArguments(x) == 0;
    }
    const auto fresh = factory ? "alloc#" + to_string(++allocation) : "";

    for (auto &s : paths) {
      auto old = s.cells.at(dst);
      string v;
      if (reset)
        v = "nullptr";
      else if (factory)
        v = fresh;
      else if (!moved.empty()) {
        v = s.cells.at(moved);
        s.cells[moved] = "nullptr";
      } else
        v = value(x, s);
      s.cells[dst] = v;
      now.insert(v);
      if (!strong.contains(dst) || !old.starts_with("alloc#") || old == v)
        continue;
      vector<string> holders;
      for (auto &a : strong)
        if (s.cells.contains(a) && s.cells.at(a) == old)
          holders.push_back(a);
      auto witness = s.path.empty() ? "straight-line path" : s.path;
      if (holders.size() == 1)
        sole.insert(holders.front() + " → " + old + " · " + witness);
      if (holders.empty())
        for (auto &a : raw)
          if (s.cells.contains(a) && s.cells.at(a) == old)
            drops.insert(a + " → " + old + " · " + witness);
    }
    if (!moved.empty() && moved != dst)
      cout << "[MOVE] " << moved << " → " << dst << " · " << where(stmt)
           << "\n";
    cout << "[SET] " << dst << " → " << show(now) << " · " << where(stmt)
         << "\n";
    for (auto &owner : sole)
      cout << "[SOLE] " << owner << " · only tracked owner after updating "
           << dst << " · " << where(stmt) << "\n";
    for (auto &d : drops)
      cout << "[DROP] " << dst << " · " << where(stmt)
           << " · last tracked owner released while a reference remains " << d
           << "\n";
  }

  void split(CXCursor stmt, const vector<CXCursor> &xs, Paths &paths) {
    if (xs.size() != 2 && xs.size() != 3)
      stop(stmt, "complex if condition");
    auto cond = unwrap(xs[0]);
    string flag;
    bool neg = false;
    if (cond.kind == CXCursor_UnaryOperator &&
        clang_getCursorUnaryOperatorKind(cond) == CXUnaryOperator_LNot) {
      neg = true;
      cond = unwrap(children(cond).at(0));
    }
    if (cond.kind == CXCursor_DeclRefExpr &&
        clang_getCursorReferenced(cond).kind == CXCursor_ParmDecl &&
        clang_getCanonicalType(clang_getCursorType(cond)).kind == CXType_Bool)
      flag = name(cond);
    auto op = clang_getCursorBinaryOperatorKind(cond);
    if (flag.empty() && op != CXBinaryOperator_EQ && op != CXBinaryOperator_NE)
      stop(cond, "unsupported condition");
    // On the equality side a direct pointer/null comparison fixes the
    // previously unknown cell. No address is invented for the other branch.
    string nullable;
    if (flag.empty()) {
      auto pair = children(cond);
      if (pair.size() == 2)
        for (int i : {0, 1})
          if (unwrap(pair[i]).kind == CXCursor_CXXNullPtrLiteralExpr)
            nullable = path(pair[1 - i]);
    }
    Paths branches[2];
    for (auto &s : paths) {
      int known = flag.empty()
                      ? compare(cond, s)
                      : (s.flags.contains(flag) ? int(s.flags.at(flag)) : -1);
      if (known < 0 && ++forks > 255)
        stop(stmt, "path limit of 256");
      for (int b : {0, 1})
        if (known < 0 || known == b) {
          auto copy = s;
          if (raw.contains(nullable) && b == (op == CXBinaryOperator_EQ))
            copy.cells[nullable] = "nullptr";
          if (!flag.empty())
            copy.flags[flag] = b;
          copy.path += (copy.path.empty() ? "" : ", ") +
                       (flag.empty() ? where(stmt) : flag) +
                       (b ? "=true" : "=false");
          branches[b != neg].push_back(std::move(copy));
        }
    }
    ++scopes;
    execute(xs[1], branches[1]);
    if (xs.size() == 3)
      execute(xs[2], branches[0]);
    --scopes;
    paths = std::move(branches[0]);
    paths.insert(paths.end(), branches[1].begin(), branches[1].end());
  }
  void execute(CXCursor node, Paths &paths) {
    if (paths.empty())
      return;
    auto x = unwrap(node);
    auto xs = children(x);
    switch (x.kind) {
    case CXCursor_CompoundStmt:
      ++scopes;
      for (auto child : xs)
        execute(child, paths);
      --scopes;
      return;
    case CXCursor_NullStmt:
      return;
    case CXCursor_DeclStmt:
      if (scopes != 1)
        stop(x, "object in a nested scope");
      for (auto var : xs) {
        auto t = clang_getCanonicalType(clang_getCursorType(var));
        if (var.kind != CXCursor_VarDecl ||
            id(clang_getTypeDeclaration(t)) != id(root) ||
            clang_Cursor_getStorageClass(var) == CX_SC_Static)
          stop(var, "expected a local instance of the root class");
        bool fresh = false;
        for (auto c : children(var)) {
          if (clang_isExpression(c.kind) &&
              !(c.kind == CXCursor_CallExpr &&
                clang_getCursorReferenced(c).kind == CXCursor_Constructor &&
                clang_Cursor_getNumArguments(c) == 0))
            stop(var, "only construction with no arguments is supported");
          if (c.kind == CXCursor_CallExpr) {
            auto ctor = clang_getCursorDefinition(clang_getCursorReferenced(c));
            if (!clang_Cursor_isNull(ctor))
              for (auto body : children(ctor))
                if (body.kind == CXCursor_CompoundStmt &&
                    children(body).empty())
                  fresh = true;
          }
        }
        locals[id(var)] = name(var);
        track(name(var), paths, fresh);
      }
      return;
    case CXCursor_IfStmt:
      split(x, xs, paths);
      return;
    case CXCursor_ReturnStmt:
      if (!xs.empty())
        stop(x, "only a bare return is supported");
      exits.insert(exits.end(), paths.begin(), paths.end());
      paths.clear();
      return;
    case CXCursor_BinaryOperator:
      if (clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_Assign &&
          xs.size() == 2) {
        assign(x, path(xs[0]), xs[1], paths);
        return;
      }
      break;
    case CXCursor_CallExpr: {
      auto argc = clang_Cursor_getNumArguments(x);
      if (name(x) == "operator=" && argc == 2 &&
          strong.contains(path(clang_Cursor_getArgument(x, 0)))) {
        assign(x, path(clang_Cursor_getArgument(x, 0)),
               clang_Cursor_getArgument(x, 1), paths);
        return;
      }
      if (name(x) == "reset" && argc == 0 && strong.contains(receiver(x))) {
        assign(x, receiver(x), x, paths, true);
        return;
      }
      // A call on a raw pointee may mutate any tracked object. Keep only
      // the normal continuation; subsequent stores can establish new facts.
      if (argc == 0 && raw.contains(receiver(x)) &&
          clang_getCursorReferenced(x).kind == CXCursor_CXXMethod &&
          clang_getCursorType(x).kind == CXType_Void) {
        cout << "[HAVOC] " << receiver(x) << "->" << name(x) << "() · "
             << where(x)
             << " · unknown effects, discarded values for this branch\n";
        for (auto &s : paths) {
          for (auto &entry : s.cells)
            entry.second = "?";
          s.flags.clear();
        }
        return;
      }
      if (name(x) == "clang_analyzer_eval" && argc == 1) {
        set<int> answers;
        for (auto &s : paths)
          answers.insert(compare(clang_Cursor_getArgument(x, 0), s));
        string result = answers.size() != 1 || *answers.begin() < 0
                            ? "UNKNOWN"
                            : (*answers.begin() ? "TRUE" : "FALSE");
        cout << "[EVAL] " << result << " · " << where(x) << "\n";
        return;
      }
      break;
    }
    default:
      break;
    }
    stop(x, "no model for " + str(clang_getCursorKindSpelling(x.kind)) + " " +
                name(x));
  }
  void run(CXCursor fn) {
    Paths paths(1);
    method = fn.kind == CXCursor_CXXMethod && !clang_CXXMethod_isStatic(fn);
    if (method) {
      if (id(clang_getCursorSemanticParent(fn)) != id(root))
        stop(fn, "method belongs to another class");
      track("this", paths, false);
    }
    cout << "[FLOW] " << qualified(fn) << " · " << where(fn) << "\n";
    bool body = false;
    for (auto child : children(fn))
      if (child.kind == CXCursor_CompoundStmt) {
        body = true;
        execute(child, paths);
      }
    if (!body || objects.empty())
      stop(fn, "missing body or local instance of the requested type");
    exits.insert(exits.end(), paths.begin(), paths.end());
    map<string, set<string>> final;
    for (auto &s : exits)
      for (auto &[k, v] : s.cells)
        final[k].insert(v);
    for (auto &[k, vs] : final)
      cout << "[EXIT] " << k << " → " << show(vs) << "\n";
    cout << "Paths to exit: " << exits.size()
         << ". The model excludes external owners and implicit "
            "destruction on exit.\n";
  }
};
int analyze(CXCursor scope, CXCursor root, const ctors::Index &index,
            string wanted) {
  vector<CXCursor> found;
  lookup(scope, wanted, found);
  if (found.size() != 1) {
    cerr << "Expected one definition of " << wanted << ", found "
         << found.size() << "\n";
    return 2;
  }
  try {
    Interpreter(root, index).run(found.front());
    return 0;
  } catch (const Unsupported &e) {
    cout << "[UNKNOWN] " << e.why << " · analysis stopped\n";
    return 3;
  }
}

} // namespace lifegraph::flow
