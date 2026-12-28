#include "type_observations.hpp"
#include <clang/AST/RecursiveASTVisitor.h>

namespace lifegraph::core {
namespace {
using namespace clang;
class Observations : public RecursiveASTVisitor<Observations> {
  std::set<const DeclRefExpr *> pointees;

public:
  std::set<const VarDecl *> observed;

  // sizeof(*p) and sizeof(p->field[i]) inspect the pointee's type. Only
  // exempt the base of this exact path. Other arguments (including indices)
  // can still mention the handle itself.
  bool VisitUnaryExprOrTypeTraitExpr(UnaryExprOrTypeTraitExpr *trait) {
    if (trait->isArgumentType() ||
        (trait->getKind() != UETT_SizeOf && trait->getKind() != UETT_AlignOf))
      return true;
    const auto *e = trait->getArgumentExpr()->IgnoreParenImpCasts();
    for (;;) {
      if (auto *m = dyn_cast<MemberExpr>(e);
          m && isa<FieldDecl>(m->getMemberDecl()))
        e = m->getBase()->IgnoreParenImpCasts();
      else if (auto *index = dyn_cast<ArraySubscriptExpr>(e))
        e = index->getBase()->IgnoreParenImpCasts();
      else
        break;
    }
    auto *op = dyn_cast<CXXOperatorCallExpr>(e);
    if (op && (op->getOperator() == OO_Star || op->getOperator() == OO_Arrow) &&
        op->getNumArgs() == 1) {
      auto *ref = dyn_cast<DeclRefExpr>(op->getArg(0)->IgnoreParenImpCasts());
      if (ref)
        pointees.insert(ref);
    }
    return true;
  }
  bool VisitDeclRefExpr(DeclRefExpr *ref) {
    if (ref->isNonOdrUse() == NOUR_Unevaluated && !pointees.contains(ref))
      if (auto *var = dyn_cast<VarDecl>(ref->getDecl()))
        observed.insert(var);
    return true;
  }
};
} // namespace
std::set<const clang::VarDecl *>
typeObservations(const clang::FunctionDecl *fn) {
  Observations scan;
  scan.TraverseStmt(fn->getBody());
  if (auto *ctor = clang::dyn_cast<clang::CXXConstructorDecl>(fn))
    for (auto *init : ctor->inits())
      scan.TraverseStmt(init->getInit());
  return std::move(scan.observed);
}
} // namespace lifegraph::core
