#pragma once
#include "lifegraph/core/ir.hpp"
#include "lifegraph/graph/copy_audit.hpp"
#include <optional>

namespace clang {
class Stmt;
class VarDecl;
class Expr;
class FunctionDecl;
class QualType;
class DeclRefExpr;
} // namespace clang
namespace lifegraph::core {
bool sharedHandle(clang::QualType t, const Options &options);

// Events arrive from the parameter scan, in lexical order.
class CopyScan {
  using Path = std::vector<const clang::Stmt *>;
  struct Local {
    const clang::VarDecl *variable;
    const clang::Stmt *scope, *start;
    const clang::Expr *anchor;
    graph::CopySite *site;
  };
  const Options &options;
  graph::CopyAudit &facts;
  const clang::FunctionDecl *fn = nullptr;
  std::string id;
  std::vector<Local> active;
  std::optional<std::set<const clang::VarDecl *>> typeUses;
  std::map<const clang::VarDecl *, const clang::Stmt *> scopes;

  void candidate(const clang::VarDecl *var, const clang::Expr *init,
                 const clang::Stmt *start, const Path &path);
  void use(const clang::DeclRefExpr *ref, const Path &path, Local &local);
  void effect(const clang::Stmt *s, Local &local);

public:
  CopyScan(const Options &options, graph::CopyAudit &facts)
      : options(options), facts(facts) {}
  void begin(const clang::FunctionDecl *f, std::string key);
  bool observesType(const clang::VarDecl *var);
  void enter(const clang::Stmt *s, const Path &path);
  void leave(const clang::Stmt *s);
};
} // namespace lifegraph::core
