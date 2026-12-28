#include "range_copy.hpp"
#include "copy_ranges.hpp"
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Basic/SourceManager.h>

namespace lifegraph::core {
using namespace clang;
namespace {
const ClassTemplateSpecializationDecl *standardContainer(QualType t,
                                                         llvm::StringRef name) {
  auto *r = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      t.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl());
  if (!r || !r->isInStdNamespace() || !r->getIdentifier() ||
      r->getName() != name ||
      !r->getASTContext().getSourceManager().isInSystemHeader(r->getLocation()))
    return nullptr;
  return r;
}

} // namespace

// The edit spans only the declared type and identifier. The collection,
// colon and loop body remain byte-for-byte identical. The iterator must
// yield an lvalue of the actual vector element type (no proxy objects).
graph::DeclarationRange rangeDeclaration(const VarDecl *v,
                                         const CXXForRangeStmt *loop,
                                         const Expr *anchor,
                                         const Expr *element) {
  if (!anchor->isLValue() || !element->isLValue() ||
      anchor->getBeginLoc().isMacroID())
    return {};
  auto &ctx = v->getASTContext();
  auto *range = standardContainer(anchor->getType(), "vector");
  auto *before = standardContainer(v->getType(), "shared_ptr");
  auto *source = standardContainer(element->getType(), "shared_ptr");
  if (!range || !before || !source || range->getTemplateArgs().size() != 2 ||
      !ctx.hasSameUnqualifiedType(range->getTemplateArgs()[0].getAsType(),
                                  element->getType()))
    return {};
  auto dst = before->getTemplateArgs()[0].getAsType();
  auto src = source->getTemplateArgs()[0].getAsType();
  if (src->isArrayType() || src.isVolatileQualified() ||
      dst.isVolatileQualified() || !ctx.hasSameUnqualifiedType(dst, src) ||
      (src.isConstQualified() && !dst.isConstQualified()))
    return {};
  return copy_ranges::loopVariable(v, loop);
}

// Conversion from shared_ptr<T> to shared_ptr<const T> qualifies
// the pointee. A reference to the source could select a mutable overload.
// Limit this case to direct vector size queries on a member.
bool vectorSizeRead(const std::vector<const Stmt *> &path, const Stmt *scope) {
  bool field = false;
  bool dereference = false;
  for (auto it = path.rbegin(); it != path.rend() && *it != scope; ++it) {
    auto *s = *it;
    if (isa<ImplicitCastExpr, ParenExpr>(s))
      continue;
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(s);
        op && !dereference && op->getOperator() == OO_Arrow &&
        op->getNumArgs() == 1) {
      dereference = true;
      continue;
    }
    if (auto *m = dyn_cast<MemberExpr>(s); m && dereference) {
      if (isa<FieldDecl>(m->getMemberDecl()))
        field = true;
      else if (!isa<CXXMethodDecl>(m->getMemberDecl()))
        break;
      continue;
    }
    auto *c = dyn_cast<CXXMemberCallExpr>(s);
    auto *method = c ? c->getMethodDecl() : nullptr;
    if (field && method && method->isConst() && method->getIdentifier() &&
        method->getName() == "size" && !method->getNumParams() &&
        standardContainer(c->getImplicitObjectArgument()->getType(), "vector"))
      return true;
    break;
  }
  return false;
}

} // namespace lifegraph::core
