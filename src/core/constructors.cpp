#include "constructors.hpp"

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>

#include <set>
#include <unordered_set>

namespace lifegraph::core {
namespace {
using namespace clang;

// Match the identity used by FieldLoad and FieldStore, including local types.
std::string identity(const NamedDecl *decl, const std::string &source) {
  llvm::SmallString<128> usr;
  if (index::generateUSRForDecl(decl, usr))
    return {};
  return usr.str().str() + (decl->isExternallyVisible() ? "" : "@tu:" + source);
}

const Expr *unwrap(const Expr *expr) {
  while (expr) {
    expr = expr->IgnoreParenImpCasts();
    if (auto *cleanup = dyn_cast<ExprWithCleanups>(expr))
      expr = cleanup->getSubExpr();
    else if (auto *member = dyn_cast<CXXDefaultInitExpr>(expr))
      expr = member->getExpr();
    else if (auto *list = dyn_cast<InitListExpr>(expr);
             list && list->getNumInits() == 1)
      expr = list->getInit(0);
    else
      break;
  }
  return expr;
}

std::string classify(const Expr *expr, ASTContext &ctx) {
  if (!expr || expr->isValueDependent())
    return "unknown";
  if (auto *alloc = dyn_cast<CXXNewExpr>(expr))
    return alloc->getOperatorNew() && !alloc->getNumPlacementArgs() &&
                   !alloc->shouldNullCheckAllocation()
               ? "nonnull_new"
               : "unknown";
  if (isa<ImplicitValueInitExpr, CXXScalarValueInitExpr>(expr) ||
      expr->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull))
    return "null";
  if (auto *list = dyn_cast<InitListExpr>(expr); list && !list->getNumInits())
    return "null";
  return "unknown";
}
} // namespace

std::vector<graph::ConstructorFact>
constructorFacts(const CXXConstructorDecl *fn, const std::string &source) {
  std::vector<graph::ConstructorFact> result;
  auto ctor = identity(fn, source);
  if (ctor.empty())
    return result;
  auto &ctx = fn->getASTContext();
  auto &sm = ctx.getSourceManager();
  std::unordered_set<const FieldDecl *> seen;
  auto record = [&](const FieldDecl *field, const Expr *value,
                    const char *origin, SourceLocation fallback = {}) {
    if (!field || field->getParent() != fn->getParent() ||
        !field->getType()->isPointerType())
      return;
    auto id = identity(field, source);
    if (id.empty())
      return;
    seen.insert(field);
    auto *expr = unwrap(value);
    auto loc = expr ? expr->getExprLoc() : SourceLocation{};
    if (loc.isInvalid())
      loc = fallback.isValid() ? fallback : fn->getLocation();
    result.push_back({id, field->getQualifiedNameAsString(), ctor,
                      sm.getExpansionLoc(loc).printToString(sm),
                      classify(expr, ctx), origin});
  };
  for (auto *init : fn->inits())
    if (init->isMemberInitializer())
      record(init->getMember(), init->getInit(),
             init->isInClassMemberInitializer() ? "default_member" : "member",
             init->getSourceLocation());

  // Restrict body observations to top-level assignments to this object.
  // Keep multiple writes distinct, without claiming which one reaches exit.
  if (auto *body = dyn_cast_or_null<CompoundStmt>(fn->getBody()))
    for (auto *stmt : body->body()) {
      auto *op = dyn_cast_or_null<BinaryOperator>(unwrap(dyn_cast<Expr>(stmt)));
      if (!op || op->getOpcode() != BO_Assign)
        continue;
      auto *lhs = dyn_cast<MemberExpr>(op->getLHS()->IgnoreParenImpCasts());
      if (lhs && isa<CXXThisExpr>(lhs->getBase()->IgnoreParenImpCasts()))
        record(dyn_cast<FieldDecl>(lhs->getMemberDecl()), op->getRHS(),
               "body_assignment");
    }
  for (auto *field : fn->getParent()->fields())
    if (!seen.contains(field))
      record(field, nullptr,
             fn->isDelegatingConstructor() ? "delegating" : "omitted");
  return result;
}
} // namespace lifegraph::core

namespace lifegraph::graph {
nlohmann::json constructorReport(const std::vector<ConstructorFact> &facts) {
  auto report = nlohmann::json::object();
  // Inline definitions can occur in several translation units.
  for (const auto &f : std::set<ConstructorFact>(facts.begin(), facts.end()))
    report[f.field].push_back({{"name", f.name},
                               {"constructor", f.constructor},
                               {"location", f.location},
                               {"kind", f.kind},
                               {"origin", f.origin}});
  return report;
}
} // namespace lifegraph::graph
