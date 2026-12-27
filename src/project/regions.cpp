#include "lifegraph/analysis/constructors.hpp"
#include "lifegraph/project/facts.hpp"
#include "lifegraph/project/passes.hpp"
#include <algorithm>
#include <map>

namespace lifegraph::project {
using namespace std;
// Only straight-line, normal-return traces.
// No claim about allocator effects or the body of an escaping call.
namespace region_facts {
struct Unsupported {};
void require(bool ok) {
  if (!ok)
    throw Unsupported{};
}

void plainRecord(CXType t) {
  require(t.kind == CXType_Record && clang_isPODType(t) &&
          !clang_isVolatileQualifiedType(t) && !clang_isConstQualifiedType(t));
  auto rec = clang_getCursorDefinition(clang_getTypeDeclaration(t));
  require((rec.kind == CXCursor_StructDecl || rec.kind == CXCursor_ClassDecl) &&
          clang_Cursor_isNull(clang_getSpecializedCursorTemplate(rec)));
  for (auto c : children(rec)) {
    if (c.kind == CXCursor_CXXAccessSpecifier || c.kind == CXCursor_AlignedAttr)
      continue;
    require(c.kind == CXCursor_FieldDecl && !clang_Cursor_isBitField(c));
    auto ft = clang_getCanonicalType(clang_getCursorType(c));
    require(ft.kind >= CXType_Bool && ft.kind <= CXType_LongDouble &&
            !clang_isVolatileQualifiedType(ft) &&
            !clang_isConstQualifiedType(ft));
    for (auto part : children(c))
      require(typePart(part) || part.kind == CXCursor_AlignedAttr);
  }
}

struct Extractor {
  map<string, CXCursor> vars;
  Rows events, locations;

  string local(CXCursor expr) const {
    auto x = ctors::unwrap(expr);
    auto n = name(x);
    require(x.kind == CXCursor_DeclRefExpr && vars.contains(n) &&
            clang_equalCursors(clang_getCursorReferenced(x), vars.at(n)));
    return n;
  }

  string allocation(CXCursor stmt) {
    auto vs = children(stmt);
    require(vs.size() == 1 && vs.front().kind == CXCursor_VarDecl);
    auto var = vs.front();
    auto n = name(var);
    require(identifier(n) && !vars.contains(n) &&
            clang_Cursor_hasVarDeclGlobalStorage(var) == 0);
    auto ptr = clang_getCanonicalType(clang_getCursorType(var));
    require(ptr.kind == CXType_Pointer && !clang_isVolatileQualifiedType(ptr));
    auto type = clang_getPointeeType(ptr);
    plainRecord(type);
    auto init = clang_getNullCursor();
    for (auto c : children(var)) {
      if (typePart(c))
        continue;
      require(c.kind == CXCursor_CXXNewExpr && clang_Cursor_isNull(init));
      init = c;
    }
    require(!clang_Cursor_isNull(init) &&
            clang_equalTypes(
                ptr, clang_getCanonicalType(clang_getCursorType(init))));
    auto words = tokens(init);
    require(!words.empty() && words.front() == "new");
    for (auto &word : words)
      require(word != "[" && word != "]");
    auto parts = children(init);
    require(!parts.empty());
    auto last = parts.back();
    parts.pop_back();
    for (auto c : parts)
      require(typePart(c));
    require((last.kind == CXCursor_CallExpr &&
             clang_getCursorReferenced(last).kind == CXCursor_Constructor &&
             clang_Cursor_getNumArguments(last) == 0 &&
             children(last).empty()) ||
            (last.kind == CXCursor_InitListExpr && children(last).empty()));
    auto size = clang_Type_getSizeOf(type), align = clang_Type_getAlignOf(type);
    require(size > 0 && align > 0);
    vars.emplace(n, var);
    return obj({{"op", q("alloc")},
                {"id", q(n)},
                {"size", to_string(size)},
                {"align", to_string(align)}});
  }

  string event(CXCursor stmt) {
    if (stmt.kind == CXCursor_DeclStmt)
      return allocation(stmt);
    auto xs = children(stmt);
    string op, n;
    if (stmt.kind == CXCursor_CXXDeleteExpr && xs.size() == 1) {
      n = local(xs.front());
      require(tokens(stmt) == Rows{"delete", n});
      op = "free";
    } else if (stmt.kind == CXCursor_BinaryOperator && xs.size() == 2 &&
               clang_getCursorBinaryOperatorKind(stmt) ==
                   CXBinaryOperator_Assign) {
      auto f = clang_getCursorReferenced(xs.front());
      require(xs.front().kind == CXCursor_MemberRefExpr &&
              f.kind == CXCursor_FieldDecl &&
              clang_getCanonicalType(clang_getCursorType(f)).kind ==
                  CXType_Int &&
              xs.back().kind == CXCursor_IntegerLiteral);
      auto base = children(xs.front());
      require(base.size() == 1);
      n = local(base.front());
      op = "use";
    } else if (stmt.kind == CXCursor_CallExpr && xs.size() == 2) {
      auto decl = clang_getCursorReferenced(stmt);
      auto ref = ctors::unwrap(xs.front());
      require(ref.kind == CXCursor_DeclRefExpr &&
              decl.kind == CXCursor_FunctionDecl &&
              clang_equalCursors(clang_getCursorReferenced(ref), decl) &&
              clang_Cursor_isNull(clang_getSpecializedCursorTemplate(decl)) &&
              !clang_Cursor_isVariadic(decl) &&
              clang_Cursor_getNumArguments(decl) == 1 &&
              clang_Cursor_getNumArguments(stmt) == 1 &&
              clang_getCursorResultType(decl).kind == CXType_Void);
      n = local(xs.back());
      auto param = clang_Cursor_getArgument(decl, 0);
      require(clang_equalTypes(
          clang_getCanonicalType(clang_getCursorType(param)),
          clang_getCanonicalType(clang_getCursorType(vars.at(n)))));
      op = "escape";
    } else {
      throw Unsupported{};
    }
    return obj({{"op", q(op)}, {"id", q(n)}});
  }
};
} // namespace region_facts

string regionFacts(CXCursor fn) {
  if (fn.kind != CXCursor_FunctionDecl ||
      clang_Cursor_getNumArguments(fn) != 0 || clang_Cursor_isVariadic(fn) ||
      clang_getCursorResultType(fn).kind != CXType_Void ||
      !clang_Cursor_isNull(clang_getSpecializedCursorTemplate(fn)))
    return "null";
  auto parts = children(fn);
  if (parts.size() != 1 || parts.front().kind != CXCursor_CompoundStmt)
    return "null";
  region_facts::Extractor extractor;
  try {
    for (auto stmt : children(parts.front())) {
      extractor.events.push_back(extractor.event(stmt));
      extractor.locations.push_back(q(loc(stmt)));
    }
  } catch (const region_facts::Unsupported &) {
    return "null";
  }
  if (extractor.vars.empty())
    return "null";
  return obj({{"events", arr(extractor.events)},
              {"locations", arr(extractor.locations)}});
}

// A direct call
// records the callee declaration even when the defining TU is not available.
// The consumer must decide whether a summary can actually be substituted.
namespace inference {
using region_facts::require;

bool directVoid(CXCursor fn) {
  return fn.kind == CXCursor_FunctionDecl && !id(fn).empty() &&
         clang_Cursor_isNull(clang_getSpecializedCursorTemplate(fn)) &&
         clang_getCursorResultType(fn).kind == CXType_Void &&
         !clang_Cursor_isVariadic(fn);
}

CXType pointer(CXCursor decl) {
  auto type = clang_getCanonicalType(clang_getCursorType(decl));
  require(type.kind == CXType_Pointer && !clang_isVolatileQualifiedType(type));
  return type;
}

struct Extractor : region_facts::Extractor {
  Rows params;

  void parameter(CXCursor param) {
    auto key = name(param);
    require(identifier(key) && !vars.contains(key));
    for (auto part : children(param))
      require(typePart(part));
    region_facts::plainRecord(clang_getPointeeType(pointer(param)));
    vars.emplace(key, param);
    params.push_back(q(key));
  }

  string declaration(CXCursor stmt) {
    auto decls = children(stmt);
    require(decls.size() == 1 && decls.front().kind == CXCursor_VarDecl);
    auto var = decls.front();
    auto key = name(var);
    require(identifier(key) && !vars.contains(key) &&
            clang_Cursor_hasVarDeclGlobalStorage(var) == 0);
    auto type = pointer(var);
    auto initializer = clang_getNullCursor();
    for (auto child : children(var)) {
      if (typePart(child))
        continue;
      require(clang_Cursor_isNull(initializer) &&
              clang_isExpression(child.kind));
      initializer = child;
    }
    require(!clang_Cursor_isNull(initializer));
    if (initializer.kind == CXCursor_CXXNewExpr) {
      auto alloc = allocation(stmt);
      auto record = clang_getTypeDeclaration(clang_getPointeeType(type));
      require(!name(record).empty());
      alloc.insert(alloc.size() - 1, ",\"type\":" + q(qualified(record)));
      return alloc;
    }
    auto src = local(initializer);
    require(clang_equalTypes(type, pointer(vars.at(src))));
    vars.emplace(key, var);
    return obj({{"op", q("alias")}, {"id", q(key)}, {"source", q(src)}});
  }

  string call(CXCursor stmt) const {
    auto fn = clang_getCursorReferenced(stmt);
    require(directVoid(fn));
    int n = clang_Cursor_getNumArguments(fn);
    auto expressions = children(stmt);
    require(n >= 0 && n == clang_Cursor_getNumArguments(stmt) &&
            expressions.size() == static_cast<size_t>(n) + 1);
    auto target = ctors::unwrap(expressions.front());
    require(target.kind == CXCursor_DeclRefExpr &&
            clang_equalCursors(clang_getCursorReferenced(target), fn));
    Rows args;
    for (int i = 0; i < n; ++i) {
      auto key = local(clang_Cursor_getArgument(stmt, i));
      auto param = clang_Cursor_getArgument(fn, i);
      require(clang_equalTypes(pointer(param), pointer(vars.at(key))));
      args.push_back(q(key));
    }
    return obj({{"op", q("call")},
                {"callee", q(id(fn))},
                {"name", q(qualified(fn))},
                {"args", arr(args)}});
  }

  void append(CXCursor stmt) {
    auto row = stmt.kind == CXCursor_DeclStmt   ? declaration(stmt)
               : stmt.kind == CXCursor_CallExpr ? call(stmt)
                                                : event(stmt);
    row.insert(row.size() - 1, ",\"location\":" + q(loc(stmt)));
    events.push_back(std::move(row));
  }
};
} // namespace inference

string inferenceFacts(CXCursor fn) {
  if (!inference::directVoid(fn))
    return "null";
  try {
    inference::Extractor out;
    auto body = clang_getNullCursor();
    for (auto part : children(fn)) {
      if (part.kind == CXCursor_ParmDecl)
        out.parameter(part);
      else if (part.kind == CXCursor_CompoundStmt && clang_Cursor_isNull(body))
        body = part;
      else if (part.kind != CXCursor_NamespaceRef)
        return "null";
    }
    if (clang_Cursor_isNull(body) ||
        static_cast<int>(out.params.size()) != clang_Cursor_getNumArguments(fn))
      return "null";
    for (auto stmt : children(body))
      out.append(stmt);
    return obj({{"params", arr(out.params)}, {"events", arr(out.events)}});
  } catch (const region_facts::Unsupported &) {
    return "null";
  }
}

} // namespace lifegraph::project
