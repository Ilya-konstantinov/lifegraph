#include "lifegraph/analysis/dependencies.hpp"
#include "lifegraph/analysis/plan.hpp"
#include "lifegraph/analysis/queue.hpp"
#include "lifegraph/analysis/repair.hpp"
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <sstream>

namespace lifegraph {
using namespace std;
string chain(const vector<string> &v) {
  string out;
  for (auto &x : v)
    out += (out.empty() ? "" : " → ") + x;
  return out;
}
// A constructor initializer has a MemberRef followed by its expression.
// Treat reading B to initialize A as a strict declaration constraint B before
// A.
void constructorEdges(CXCursor ctor, const vector<Field> &fs,
                      vector<Edge> &edges) {
  string target;
  for (auto node : children(ctor)) {
    if (node.kind == CXCursor_CompoundStmt)
      break;
    if (node.kind == CXCursor_MemberRef) {
      auto ref = clang_getCursorReferenced(node);
      target = ref.kind == CXCursor_FieldDecl ? name(ref) : "";
      continue;
    }
    if (target.empty() || !clang_isExpression(node.kind))
      continue;
    walk(node, [&](CXCursor x) {
      if (x.kind != CXCursor_MemberRefExpr)
        return;
      auto base = children(x);
      if (!base.empty() &&
          (base.size() != 1 || base.front().kind != CXCursor_CXXThisExpr))
        return;
      for (auto &f : fs)
        if (clang_equalCursors(f.cursor, clang_getCursorReferenced(x)))
          edges.push_back(
              {target, name(f.cursor), "initializer list " + where(x), false});
    });
    target.clear();
  }
}

struct Uses {
  map<string, string> paths;
  set<string> visited;
  bool unknown = false;
  void trace(CXCursor method, CXCursor record, string path) {
    if (!visited.insert(id(method)).second)
      return;
    auto def = clang_getCursorDefinition(method);
    if (clang_Cursor_isNull(def)) {
      if (!clang_CXXMethod_isDefaulted(method)) {
        unknown = true;
        cout << "[UNKNOWN] Missing body for " << path << " · " << where(method)
             << "\n";
      }
      return;
    }
    walk(def, [&](CXCursor x) {
      auto ref = clang_getCursorReferenced(x);
      if (x.kind == CXCursor_MemberRefExpr && ref.kind == CXCursor_FieldDecl)
        paths.emplace(id(ref), path + " · " + where(x));
      if (x.kind == CXCursor_CallExpr && ref.kind == CXCursor_CXXMethod &&
          id(clang_getCursorSemanticParent(ref)) == id(record))
        trace(ref, record, path + " → " + name(ref));
    });
  }
};

// Only reuse an existing public nonthrowing method consisting of precisely
// this->field.reset(). Never infer that a method is safe from its name.
string detachCall(const Field &f, const Field &dep) {
  if (f.mode != "shared_ptr" && f.mode != "value" && f.mode != "unique_ptr")
    return {};
  string call;
  for (auto m : children(f.record)) {
    if (m.kind == CXCursor_CXXBaseSpecifier ||
        (m.kind == CXCursor_Destructor && !clang_CXXMethod_isDefaulted(m)))
      return {};
    if (m.kind != CXCursor_CXXMethod || clang_CXXMethod_isVirtual(m) ||
        clang_CXXMethod_isStatic(m) ||
        clang_getCXXAccessSpecifier(m) != CX_CXXPublic ||
        clang_Cursor_getNumArguments(m) != 0 ||
        clang_getCursorResultType(m).kind != CXType_Void ||
        clang_getCursorExceptionSpecificationType(m) !=
            CXCursor_ExceptionSpecificationKind_BasicNoexcept ||
        clang_Type_getCXXRefQualifier(clang_getCursorType(m)) ==
            CXRefQualifier_RValue ||
        !name(m).starts_with("detach"))
      continue;
    auto def = clang_getCursorDefinition(m);
    if (clang_Cursor_isNull(def))
      continue;
    for (auto body : children(def)) {
      if (body.kind != CXCursor_CompoundStmt)
        continue;
      auto stmts = children(body);
      if (stmts.size() != 1 || stmts[0].kind != CXCursor_CallExpr ||
          name(stmts[0]) != "reset" ||
          clang_Cursor_getNumArguments(stmts[0]) != 0)
        continue;
      auto nodes = children(stmts[0]);
      if (nodes.size() != 1 || nodes[0].kind != CXCursor_MemberRefExpr)
        continue;
      auto base = children(nodes[0]);
      while (base.size() == 1 && base[0].kind == CXCursor_UnexposedExpr)
        base = children(base[0]);
      if (base.size() != 1 || base[0].kind != CXCursor_MemberRefExpr ||
          !clang_equalCursors(clang_getCursorReferenced(base[0]), dep.cursor))
        continue;
      auto obj = children(base[0]);
      if (!obj.empty() &&
          (obj.size() != 1 || obj[0].kind != CXCursor_CXXThisExpr))
        continue;
      auto n = name(f.cursor);
      call = (f.mode == "value" ? n + "." : "if (" + n + ") " + n + "->") +
             name(m) + "();  // " + where(m);
    }
  }
  return call;
}

void suggestStages(const vector<string> &order,
                   const vector<pair<string, string>> &constraints,
                   const vector<Edge> &edges) {
  vector<bool> allowed;
  for (auto &e : edges)
    allowed.push_back(!e.detach.empty());
  auto solution = analysis::repair(order, constraints, allowed);
  if (solution.exhausted)
    cout << "[LIMIT] Search budget exhausted. Minimality remains unproven.\n";
  if (solution.order.empty()) {
    cout << "No plan found with the available detach methods. Keep the "
            "dependencies until manual review.\n";
    return;
  }
  cout
      << "[STAGES] Candidate plan after all tasks stop and all accesses to the "
         "detached references have ended.\n";
  for (auto i : solution.removed)
    cout << "  " << edges[i].detach << "\n";
  cout << "  Then destroy: " << chain(solution.order) << "\n";
  auto fields = solution.order;
  reverse(fields.begin(), fields.end());
  cout << "  Declaration order: " << chain(fields) << "\n"
       << "Check external owners, reentrancy, and accesses from other "
          "destructors.\n";
}
// A lexical inventory of explicit cleanup, separate from inferred lifetime
// constraints. In particular a reset is not necessarily a last release.
struct Cleanup {
  CXCursor root;
  set<string> active;
  map<string, string> rangeVars;
  unsigned budget = 128;
  void visit(CXCursor node, string path, bool conditional) {
    auto k = node.kind;
    if (k == CXCursor_LambdaExpr || k == CXCursor_ClassDecl ||
        k == CXCursor_StructDecl)
      return;
    auto xs = children(node);
    if (k == CXCursor_CXXForRangeStmt && xs.size() == 3 &&
        xs.front().kind == CXCursor_VarDecl &&
        clang_getCursorType(xs.front()).kind == CXType_LValueReference) {
      auto source = memberPath(xs[1], root);
      if (!source.empty()) {
        auto key = id(xs.front());
        rangeVars[key] = source + "[…]";
        visit(xs[2], path, true);
        rangeVars.erase(key);
        return;
      }
    }
    conditional |= k == CXCursor_IfStmt || k == CXCursor_WhileStmt ||
                   k == CXCursor_ForStmt || k == CXCursor_CXXForRangeStmt ||
                   k == CXCursor_DoStmt || k == CXCursor_ConditionalOperator ||
                   k == CXCursor_SwitchStmt || k == CXCursor_CXXCatchStmt ||
                   k == CXCursor_BinaryOperator;
    auto emit = [&](string action) {
      cout << "[CLEANUP] " << action << " · "
           << (conditional ? "branch/loop" : "straight-line") << " · " << path
           << " · " << where(node) << "\n";
    };
    if (k == CXCursor_CXXDeleteExpr && xs.size() == 1) {
      auto target = memberPath(xs.front(), root);
      if (!target.empty())
        emit("delete " + target);
    }
    if (k == CXCursor_CallExpr && !xs.empty() &&
        xs.front().kind == CXCursor_MemberRefExpr) {
      auto base = children(xs.front());
      auto target = clang_getCursorReferenced(node);
      auto op = name(node);
      static const set<string> actions = {
          "reset", "clear", "Unref",    "Release", "Wait",
          "wait",  "join",  "join_for", "stop",    "UnlockFile",
          "close", "Close", "detach"};
      if (base.size() == 1 && actions.contains(op)) {
        auto obj = memberPath(base.front(), root);
        if (obj.empty() && base.front().kind == CXCursor_DeclRefExpr) {
          auto it = rangeVars.find(id(clang_getCursorReferenced(base.front())));
          if (it != rangeVars.end())
            obj = it->second;
        }
        if (!obj.empty())
          emit(obj + "." + op);
      }
      if ((base.empty() ||
           (base.size() == 1 && base.front().kind == CXCursor_CXXThisExpr)) &&
          target.kind == CXCursor_CXXMethod &&
          !clang_CXXMethod_isVirtual(target) &&
          !clang_CXXMethod_isStatic(target) &&
          id(clang_getCursorSemanticParent(target)) == id(root))
        method(target, path + " → " + op, conditional);
    }
    for (auto x : xs)
      visit(x, path, conditional);
  }
  void method(CXCursor m, string path, bool conditional = false) {
    auto d = clang_getCursorDefinition(m);
    if (clang_Cursor_isNull(d) || clang_CXXMethod_isDefaulted(m))
      return;
    if (budget == 0 || !active.insert(id(m)).second) {
      cout << "[LIMIT] Incomplete chain " << path << "\n";
      return;
    }
    --budget;
    for (auto body : children(d))
      if (body.kind == CXCursor_CompoundStmt)
        visit(body, path, conditional);
    active.erase(id(m));
  }
};

// Look for container[key] = shared_field in a constructor, avoiding conversions
// or expressions with arbitrary nested calls on the right hand side.
void copies(CXCursor ctor, CXCursor root, const vector<Field> &fs) {
  walk(ctor, [&](CXCursor x) {
    if (x.kind != CXCursor_CallExpr || name(x) != "operator=" ||
        clang_Cursor_getNumArguments(x) != 2)
      return;
    auto lhs = clang_Cursor_getArgument(x, 0);
    auto rhs = memberPath(clang_Cursor_getArgument(x, 1), root);
    if (lhs.kind != CXCursor_CallExpr || name(lhs) != "operator[]" ||
        clang_Cursor_getNumArguments(lhs) != 2)
      return;
    auto container = memberPath(clang_Cursor_getArgument(lhs, 0), root);
    if (container.empty())
      return;
    for (auto &f : fs)
      if (isShared(f.mode) && name(f.cursor) == rhs)
        cout << "[COPY] " << container << "[…] ← " << rhs << " · " << where(x)
             << "\n";
  });
}
int analyze(CXCursor root, string dot, const ctors::Index &index) {
  auto links = ctors::instantiate(root, index);
  auto fs = fields(root);
  auto observed = bindings(root);
  vector<string> order;
  map<string, vector<string>> owners;
  vector<Edge> edges;
  bool incomplete = false;
  cout << "Class " << qualified(root) << " · " << where(root) << "\n";
  for (auto &f : fs) {
    auto n = name(f.cursor);
    if (n.empty()) {
      cerr << "Unnamed fields are unsupported\n";
      return 2;
    }
    order.push_back(n);
    cout << "  " << n << " : " << f.mode << " <" << f.type << ">\n";
    if (!f.key.empty() && f.mode != "raw/ref" && f.mode != "weak_ptr")
      owners[f.key].push_back(n);
  }
  if (order.empty()) {
    cerr << "No fields to analyze\n";
    return 2;
  }
  for (auto m : children(root)) {
    if (m.kind == CXCursor_Destructor ||
        (m.kind == CXCursor_CXXMethod && name(m) == "shutdown")) {
      Cleanup trace{root, {}, {}};
      trace.method(m, name(m));
    }
    if (m.kind == CXCursor_Constructor) {
      auto d = clang_getCursorDefinition(m);
      if (!clang_Cursor_isNull(d))
        copies(d, root, fs);
    }
  }
  cout << "\nConstraints assuming one owner per resource\n";
  // Detect common invalidations, including out-of-line definitions in this TU.
  for (auto m : children(root)) {
    if (m.kind != CXCursor_CXXMethod && m.kind != CXCursor_Destructor &&
        m.kind != CXCursor_Constructor)
      continue;
    auto d = clang_getCursorDefinition(m);
    if (clang_Cursor_isNull(d)) {
      if (!clang_CXXMethod_isDefaulted(m) && !clang_CXXMethod_isDeleted(m)) {
        cout << "[UNKNOWN] Missing definition for " << name(m) << " · "
             << where(m) << "\n";
        incomplete = true;
      }
      continue;
    }
    set<string> written;
    if (m.kind == CXCursor_Constructor)
      constructorEdges(d, fs, edges);
    walk(d, [&](CXCursor x) {
      bool manual =
          !sharedFields.empty() && x.kind == CXCursor_BinaryOperator &&
          clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_Assign;
      if (!manual && x.kind != CXCursor_CallExpr)
        return;
      auto op = manual ? string("operator=") : name(x);
      CXCursor target = clang_getNullCursor();
      if (manual) {
        auto parts = children(x);
        if (parts.size() != 2)
          return;
        target = ctors::unwrap(parts.front());
        if (target.kind != CXCursor_MemberRefExpr ||
            field(clang_getCursorReferenced(target)).mode != "shared")
          return;
      } else if (op == "operator=" && clang_Cursor_getNumArguments(x) == 2)
        target = clang_Cursor_getArgument(x, 0);
      if (!clang_Cursor_isNull(target) && m.kind == CXCursor_Constructor) {
        vector<string> lhs;
        walk(target, [&](CXCursor y) {
          if (y.kind == CXCursor_MemberRefExpr &&
              clang_getCursorReferenced(y).kind == CXCursor_FieldDecl)
            lhs.push_back(id(clang_getCursorReferenced(y)));
        });
        if (!lhs.empty() && !written.insert(chain(lhs)).second) {
          incomplete = true;
          cout << "[UNKNOWN] Reassignment in constructor · " << where(x)
               << "\n";
        }
      }
      if (op != "reset" && op != "swap" && op != "move" &&
          !(op == "operator=" && m.kind != CXCursor_Constructor))
        return;
      walk(manual ? target : x, [&](CXCursor y) {
        if (y.kind != CXCursor_MemberRefExpr)
          return;
        for (auto &f : fs)
          if ((isShared(f.mode) || f.mode == "unique_ptr") &&
              clang_equalCursors(f.cursor, clang_getCursorReferenced(y))) {
            cout << "[UNKNOWN] Possible ownership change for " << name(f.cursor)
                 << " · " << op << " " << where(x) << "\n";
            incomplete = true;
          }
      });
    });
  }
  // Root default member initializers run in declaration order.
  for (auto &f : fs) {
    walk(f.cursor, [&](CXCursor x) {
      if (x.kind != CXCursor_MemberRefExpr)
        return;
      auto ref = clang_getCursorReferenced(x);
      for (auto &other : fs)
        if (clang_equalCursors(ref, other.cursor))
          edges.push_back({name(f.cursor), name(other.cursor),
                           "initializer " + where(x), false});
    });
    if (f.mode == "raw/ref" || f.mode == "weak_ptr" || f.key.empty())
      continue;
    if (clang_Cursor_isNull(f.record)) {
      cout << "[UNKNOWN] Missing definition for " << f.type << "\n";
      incomplete = true;
      continue;
    }
    auto deps = fields(f.record);
    Uses usage;
    for (auto m : children(f.record))
      if (m.kind == CXCursor_Destructor)
        usage.trace(m, f.record, name(m));
    incomplete |= usage.unknown;
    auto &uses = usage.paths;
    for (auto &dep : deps) {
      if (dep.mode == "value" || dep.mode == "weak_ptr" || dep.key.empty())
        continue;
      auto match = owners[dep.key];
      auto key = make_pair(id(f.cursor), id(dep.cursor));
      auto seen = observed[key];
      auto path = name(f.cursor) + "." + name(dep.cursor);
      auto &initial = links.known[key];
      bool fromCtor = !initial.empty();
      if (!fromCtor && seen.empty() && links.unresolved.contains(key)) {
        cout << "[UNKNOWN] " << path << " · unknown source in constructor\n";
        incomplete = true;
        continue;
      }
      if (fromCtor && (links.unresolved.contains(key) || !seen.empty() ||
                       initial.size() != 1)) {
        cout << "[UNKNOWN] " << path
             << " · ambiguous initializers or reassignment\n";
        incomplete = true;
        continue;
      }
      if (fromCtor)
        seen = initial;
      if (!seen.empty())
        erase_if(match, [&](auto &n) { return !seen.contains(n); });
      // A raw link back to the same record type (e.g. list prev/next)
      // cannot establish a strict order of destruction on its own.
      if (seen.empty() && f.key == dep.key) {
        cout << "[UNKNOWN] " << path
             << " · recursive type with unknown reference target\n";
        incomplete = true;
        continue;
      }
      if (match.size() != 1 || seen.size() > 1) {
        cout << "[UNKNOWN] " << path
             << " · candidate owning fields: " << match.size() << "\n";
        incomplete = true;
        continue;
      }
      auto access = uses.find(id(dep.cursor));
      auto reason = path + " " + where(dep.cursor);
      if (fromCtor) {
        cout << "[BIND] " << path << " → " << match.front()
             << " · during initialization · " << initial.begin()->second
             << "\n";
        set<string> writes;
        if (index.writes.contains(key))
          writes = index.writes.at(key);
        if (index.localWrites.contains(key.second)) {
          auto &sites = index.localWrites.at(key.second);
          writes.insert(sites.begin(), sites.end());
        }
        if (!writes.empty()) {
          for (auto &site : writes)
            cout << "[WRITE] " << path << " · possible overwrite at " << site
                 << "\n";
          incomplete = true;
          continue;
        }
        reason += " · constructor parameter " + initial.begin()->second;
      } else if (!seen.empty())
        reason += " · assignment " + seen.begin()->second;
      else
        reason += " · type match only";
      if (access != uses.end())
        reason += " · referenced by destructor " + access->second;
      else
        reason += " · assume access throughout the object's lifetime";
      edges.push_back({name(f.cursor), match.front(), reason,
                       isShared(dep.mode) && !seen.empty() && !fromCtor});
      if (edges.back().shared && dep.mode == "shared_ptr" &&
          access == uses.end())
        edges.back().detach = detachCall(f, dep);
    }
  }
  vector<pair<string, string>> constraints;
  set<tuple<string, string, string>> printed;
  for (auto &e : edges) {
    if (printed.emplace(e.from, e.to, e.reason).second)
      cout << "  " << e.from << " → " << e.to << " · " << e.reason << "\n";
    constraints.emplace_back(e.from, e.to);
  }
  if (!dot.empty()) {
    auto fp = fopen(dot.c_str(), "wx");
    if (!fp) {
      perror("DOT");
      return 2;
    }
    fprintf(fp, "digraph shutdown {\n  rankdir=LR;\n");
    for (auto &s : order)
      fprintf(fp, "  \"%s\";\n", s.c_str());
    for (auto &e : edges)
      fprintf(fp, "  \"%s\" -> \"%s\";\n", e.from.c_str(), e.to.c_str());
    fprintf(fp, "}\n");
    if (fclose(fp)) {
      perror("DOT");
      return 2;
    }
  }
  reverse(order.begin(), order.end());
  cout << "\nReverse declaration order (after the destructor body): "
       << chain(order) << "\n";
  auto result = analysis::plan(order, constraints);
  set<string> sharedNames;
  for (auto &f : fs)
    if (isShared(f.mode))
      sharedNames.insert(name(f.cursor));
  auto q = analysis::queues(root, sharedNames);
  for (auto &line : q.lines)
    cout << line << "\n";
  if (!result.cycle.empty()) {
    cout << "[CYCLE] " << chain(result.cycle)
         << "\nReordering fields alone cannot satisfy these constraints.\n";
    if (!incomplete && q.allJoined)
      suggestStages(order, constraints, edges);
    else
      cout << "[PARTIAL] Check missing information and task completion before "
              "choosing a detach operation.\n";
    return 1;
  }
  if (incomplete)
    cout << "[PARTIAL] The plan covers only known dependencies.\n";
  cout << "Candidate · destruction order under these constraints: "
       << chain(result.order) << "\n";
  reverse(result.order.begin(), result.order.end());
  cout << "Declaration order: " << chain(result.order) << "\n";
  if (!incomplete && q.lines.empty())
    for (auto &e : edges)
      if (e.shared)
        cout << "[REVIEW] " << e.reason
             << " · consider T* or T& while retaining the owner " << e.to
             << "\n";
  if (!incomplete && q.lines.empty() && !edges.empty() &&
      all_of(fs.begin(), fs.end(), [](auto &f) { return isShared(f.mode); }) &&
      all_of(edges.begin(), edges.end(), [](auto &e) { return e.shared; })) {
    cout << "[REVIEW] Candidate by-value storage (requires changes to "
            "constructors):\n";
    for (auto &n : result.order)
      for (auto &f : fs)
        if (name(f.cursor) == n)
          cout << "  " << f.type << " " << n << ";\n";
  }
  cout << "Check object identity, constructors, reset operations, moves, "
          "external references, and tasks.\n"
          "Releasing one owner may leave the object alive. This plan "
          "does not establish safety.\n";
  return 0;
}

} // namespace lifegraph
