#include "lifegraph/project/index.hpp"
#include "lifegraph/analysis/dependencies.hpp"
#include "lifegraph/analysis/extract.hpp"
#include "lifegraph/analysis/flow.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <cstdlib>
#include <iostream>
#include <sstream>

namespace lifegraph::project {
using namespace std;
// Follow element types, never allocators/deleters or arbitrary template
// arguments.
void elements(CXType type, string path, Rows &out, unsigned depth = 0) {
  if (depth > 8)
    return;
  auto t = clang_getCanonicalType(type);
  if (t.kind == CXType_ConstantArray) {
    elements(clang_getArrayElementType(t), path + "[]", out, depth + 1);
    return;
  }
  auto decl = clang_getTypeDeclaration(t);
  auto n = name(decl);
  bool standard = qualified(decl).starts_with("std::");
  static const set<string> sequences = {
      "vector", "deque",         "list",     "forward_list",       "array",
      "set",    "unordered_set", "multiset", "unordered_multiset", "optional",
      "queue",  "stack"};
  static const set<string> maps = {"map", "unordered_map", "multimap",
                                   "unordered_multimap"};
  if (standard && (sequences.contains(n) || maps.contains(n))) {
    bool mapLike = maps.contains(n);
    if (mapLike)
      elements(clang_Type_getTemplateArgumentAsType(t, 0), path + "[key]", out,
               depth + 1);
    elements(clang_Type_getTemplateArgumentAsType(t, mapLike ? 1 : 0),
             path + "[]", out, depth + 1);
    return;
  }
  if (!depth)
    return;
  string mode = "value";
  if (auto wrapper = wrapperMode(t); !wrapper.empty()) {
    mode = wrapper;
    t = clang_Type_getTemplateArgumentAsType(t, 0);
  } else if (t.kind == CXType_Pointer) {
    mode = "raw/ref";
    t = clang_getPointeeType(t);
  }
  auto target = id(clang_getTypeDeclaration(t));
  if (!target.empty())
    out.push_back(
        obj({{"name", q(path)}, {"target", q(target)}, {"mode", q(mode)}}));
}
string describe(CXCursor cls) {
  Rows members, initial;
  for (auto &f : fields(cls)) {
    Rows nested;
    elements(clang_getCursorType(f.cursor), name(f.cursor), nested);
    members.push_back(obj({{"name", q(name(f.cursor))},
                           {"id", q(id(f.cursor))},
                           {"mode", q(f.mode)},
                           {"elements", arr(nested)},
                           {"type", q(f.type)},
                           {"target", q(f.key)},
                           {"location", q(loc(f.cursor))}}));
    walk(f.cursor, [&](CXCursor x) {
      if (x.kind == CXCursor_MemberRefExpr && !memberPath(x, cls).empty())
        initial.push_back(arr({q(name(f.cursor)), q(name(x)), q(loc(x))}));
    });
  }
  return obj({{"id", q(id(cls))},
              {"name", q(qualified(cls))},
              {"fields", arr(members)},
              {"location", q(loc(cls))},
              {"initial", arr(initial)}});
}
string constructor(CXCursor ctor, CXCursor cls) {
  Rows transfers, receivers, order;
  for (auto &[fieldID, t] : ctors::summarize(ctor).fields)
    transfers.push_back(
        arr({q(fieldID), to_string(t.slot),
             q(t.form == ctors::Form::address     ? "address"
               : t.form == ctors::Form::reference ? "reference"
                                                  : "shared")}));
  vector<Edge> edges;
  constructorEdges(ctor, fields(cls), edges);
  for (auto &e : edges)
    order.push_back(arr({q(e.from), q(e.to), q(loc(ctor))}));
  ctors::initializers(ctor, [&](CXCursor receiver, CXCursor call) {
    if (field(receiver).mode != "value" || call.kind != CXCursor_CallExpr)
      return;
    auto target = clang_getCursorReferenced(call);
    if (target.kind != CXCursor_Constructor || external(target))
      return;
    Rows args;
    for (int i = 0; i < clang_Cursor_getNumArguments(call); ++i) {
      auto arg = clang_Cursor_getArgument(call, i);
      args.push_back(obj(
          {{"address", q(ctors::actual(arg, ctors::Form::address, cls))},
           {"reference", q(ctors::actual(arg, ctors::Form::reference, cls))},
           {"shared", q(ctors::actual(arg, ctors::Form::shared, cls))}}));
    }
    receivers.push_back(obj({{"field", q(name(receiver))},
                             {"callee", q(id(target))},
                             {"location", q(loc(call))},
                             {"args", arr(args)}}));
  });
  return obj({{"transfers", arr(transfers)},
              {"receivers", arr(receivers)},
              {"order", arr(order)}});
}
string traces(CXCursor fn) {
  if (fn.kind != CXCursor_FunctionDecl ||
      clang_getCursorResultType(fn).kind != CXType_Void)
    return "null";
  for (auto c : children(fn))
    if (c.kind == CXCursor_CompoundStmt) {
      auto body = children(c);
      if (body.empty() || body[0].kind != CXCursor_DeclStmt)
        return "null";
      auto vars = children(body[0]);
      if (vars.size() != 1 || vars[0].kind != CXCursor_VarDecl)
        return "null";
      auto cls = clang_getCursorDefinition(clang_getTypeDeclaration(
          clang_getCanonicalType(clang_getCursorType(vars[0]))));
      if (external(cls) || cls.kind != CXCursor_StructDecl)
        return "null";
      auto fs = fields(cls);
      if (fs.size() < 2 || fs.size() > 64 || fs[0].mode != "shared_ptr")
        return "null";
      ostringstream text;
      try {
        proof::trace(cls, fn, name(fs.front().cursor), text);
      } catch (const flow::Unsupported &) {
        return "null";
      }
      return obj({{"class", q(id(cls))}, {"text", q(text.str())}});
    }
  return "null";
}
struct Facts {
  Rows records, functions, assignments, writes;
  void function(CXCursor fn) {
    auto cls = clang_getCursorSemanticParent(fn);
    bool ctor = fn.kind == CXCursor_Constructor;
    Rows uses, calls, changes;
    walk(fn, [&](CXCursor x) {
      if (x.kind == CXCursor_MemberRefExpr) {
        auto f = clang_getCursorReferenced(x);
        if (f.kind == CXCursor_FieldDecl && !external(f))
          uses.push_back(arr({q(id(f)), q(loc(x))}));
      }
      if (!ctor && !sharedFields.empty() && x.kind == CXCursor_BinaryOperator &&
          clang_getCursorBinaryOperatorKind(x) == CXBinaryOperator_Assign) {
        auto parts = children(x);
        if (parts.size() == 2) {
          auto ref = clang_getCursorReferenced(ctors::unwrap(parts.front()));
          if (ref.kind == CXCursor_FieldDecl &&
              sharedFields.contains(qualified(ref)))
            changes.push_back(arr({q(id(ref)), q(loc(x))}));
        }
      }
      if (!ctor && x.kind == CXCursor_CallExpr &&
          (name(x) == "reset" || name(x) == "swap" || name(x) == "operator=" ||
           name(x) == "move")) {
        walk(x, [&](CXCursor y) {
          if (y.kind != CXCursor_MemberRefExpr)
            return;
          auto ref = clang_getCursorReferenced(y);
          if (ref.kind == CXCursor_FieldDecl && !external(ref))
            changes.push_back(arr({q(id(ref)), q(loc(x))}));
        });
      }
      if (x.kind == CXCursor_CallExpr) {
        auto target = clang_getCursorReferenced(x);
        if (!external(target) && !id(target).empty())
          calls.push_back(arr({q(functionId(target)), q(loc(x))}));
      }
    });
    functions.push_back(obj(
        {{"id", q(functionId(fn))},
         {"name", q(qualified(fn))},
         {"location", q(loc(fn))},
         {"parent", q(id(cls))},
         {"uses", arr(uses)},
         {"calls", arr(calls)},
         {"guarded",
          getenv("LIFEGRAPH_EVENTS") ? guarded::extract(fn) : "null"},
         {"memory_ir", getenv("LIFEGRAPH_INFER") ? memoryIR(fn) : "null"},
         {"inference", getenv("LIFEGRAPH_INFER") ? inferenceFacts(fn) : "null"},
         {"escapes", getenv("LIFEGRAPH_INFER") ? fieldEscapes(fn) : "[]"},
         {"client_flow", getenv("LIFEGRAPH_INFER") ? clientFlow(fn) : "null"},
         {"param_flow", getenv("LIFEGRAPH_INFER") ? paramFlow(fn) : "null"},
         {"returned_clients",
          getenv("LIFEGRAPH_INFER") ? returnedClients(fn) : "[]"},
         {"returned_record",
          q(getenv("LIFEGRAPH_INFER") &&
                    clang_getCanonicalType(clang_getCursorResultType(fn))
                            .kind == CXType_Record
                ? id(clang_getTypeDeclaration(
                      clang_getCanonicalType(clang_getCursorResultType(fn))))
                : "")},
         {"returned_buffers",
          getenv("LIFEGRAPH_INFER") ? returnedBuffers(fn) : "[]"},
         {"promotion", getenv("LIFEGRAPH_INFER") ? promotionFacts(fn) : "null"},
         {"region_facts",
          getenv("LIFEGRAPH_REGIONS") ? regionFacts(fn) : "null"},
         {"spawn", getenv("LIFEGRAPH_EVENTS") ? spawnFacts(fn) : "null"},
         {"worker", getenv("LIFEGRAPH_EVENTS") ? workerFacts(fn) : "null"},
         {"hold_paths", getenv("LIFEGRAPH_EVENTS") ? holdPaths(fn) : "null"},
         {"events", getenv("LIFEGRAPH_EVENTS") ? events::collect(fn) : "[]"},
         {"changes", arr(changes)},
         {"kind", q(ctor                             ? "ctor"
                    : fn.kind == CXCursor_Destructor ? "dtor"
                                                     : "function")},
         {"ctor", ctor ? constructor(fn, cls) : "null"},
         {"proof", traces(fn)}}));
  }
  void collect(CXCursor scope) {
    for (auto c : children(scope)) {
      if (external(c))
        continue;
      auto k = c.kind;
      if (k == CXCursor_Namespace || k == CXCursor_LinkageSpec ||
          k == CXCursor_UnexposedDecl)
        collect(c);
      if (!clang_isCursorDefinition(c) || id(c).empty())
        continue;
      if (k == CXCursor_StructDecl || k == CXCursor_ClassDecl) {
        if (!name(c).empty()) {
          records.push_back(describe(c));
          for (auto &[key, targets] : bindings(c))
            for (auto &[to, site] : targets)
              assignments.push_back(
                  arr({q(id(c)), q(key.first), q(key.second), q(to), q(site)}));
        }
        collect(c);
      } else if (k == CXCursor_Constructor || k == CXCursor_Destructor ||
                 k == CXCursor_CXXMethod || k == CXCursor_FunctionDecl ||
                 k == CXCursor_FunctionTemplate)
        function(c);
    }
  }
};
int emit(CXTranslationUnit tu, const ctors::Index &index) {
  set<string> paths;
  clang_getInclusions(
      tu,
      [](CXFile file, CXSourceLocation *, unsigned, CXClientData data) {
        auto s = str(clang_getFileName(file));
        if (!s.empty())
          static_cast<set<string> *>(data)->insert(s);
      },
      &paths);
  Rows includes;
  for (auto &s : paths)
    includes.push_back(q(s));
  Facts facts;
  facts.collect(clang_getTranslationUnitCursor(tu));
  for (auto &[key, sites] : index.writes)
    for (auto &site : sites)
      facts.writes.push_back(arr({q(key.first), q(key.second), q(site)}));
  for (auto &[field, sites] : index.localWrites)
    for (auto &site : sites)
      facts.writes.push_back(arr({q(""), q(field), q(site)}));
  cout << obj({{"includes", arr(includes)},
               {"records", arr(facts.records)},
               {"functions", arr(facts.functions)},
               {"assignments", arr(facts.assignments)},
               {"writes", arr(facts.writes)}})
       << "\n";
  return 0;
}

} // namespace lifegraph::project
