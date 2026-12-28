#include "range_copy.hpp"
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Lex/Lexer.h>
#include <llvm/Support/Path.h>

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
  if (v->hasAttrs() || v->isConstexpr() || v->getStorageClass() != SC_None ||
      !anchor->isLValue() || !element->isLValue() || !v->getIdentifier())
    return {};
  auto &ctx = v->getASTContext();
  auto &sm = ctx.getSourceManager();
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
  auto b = v->getBeginLoc(), name = v->getLocation(),
       colon = loop->getColonLoc();
  if (!b.isFileID() || !name.isFileID() || !colon.isFileID() ||
      !loop->getForLoc().isFileID() || !anchor->getBeginLoc().isFileID() ||
      !sm.isWrittenInSameFile(b, name) || !sm.isWrittenInSameFile(b, colon) ||
      sm.getSpellingLineNumber(b) != sm.getSpellingLineNumber(colon))
    return {};
  auto endLoc = Lexer::getLocForEndOfToken(name, 0, sm, ctx.getLangOpts());
  if (!endLoc.isFileID() || !sm.isWrittenInSameFile(b, endLoc))
    return {};
  auto begin = sm.getFileOffset(b), end = sm.getFileOffset(endLoc),
       stop = sm.getFileOffset(colon);
  auto buf = sm.getBufferData(sm.getFileID(b));
  if (begin >= end || end > stop || stop >= buf.size() || buf[stop] != ':' ||
      !buf.slice(end, stop).trim().empty())
    return {};
  auto body = buf.slice(begin, end);
  if (!body.ends_with(v->getName()) || body.contains("/*") ||
      body.contains("//") || body.contains('\\') || body.contains('#'))
    return {};
  auto file = sm.getFileEntryRefForID(sm.getFileID(b));
  if (!file)
    return {};
  auto path = file->getFileEntry().tryGetRealPathName();
  if (path.empty())
    path = sm.getFilename(b);
  if (!llvm::sys::path::is_absolute(path))
    return {};
  return {path.str(), begin, end};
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
