#include "field_audit.hpp"

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>
#include <unordered_map>
#include <unordered_set>

namespace lifegraph::core {
namespace {
using namespace clang;

// Pass an access only through transparent expression wrappers, never through
// an arbitrary descendant (a write to x.f->g is not a write to x.f).
struct Access {
  std::string kind;
  const FunctionDecl *callee = nullptr;
  int parameter = -1;
  const ValueDecl *cursor = nullptr;
  Access(std::string kind = "read") : kind(std::move(kind)) {}
};

const ValueDecl *variable(const Expr *e) {
  e = e->IgnoreParenImpCasts();
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
      op && op->getOperator() == OO_Arrow && op->getNumArgs())
    e = op->getArg(0)->IgnoreParenImpCasts();
  if (auto *ref = dyn_cast<DeclRefExpr>(e))
    return ref->getDecl();
  return nullptr;
}

class Index {
  SourceManager &sm;
  const Options &options;
  const std::string &source;
  graph::FieldAudit &out;
  std::unordered_set<const Decl *> seen;
  std::unordered_map<const NamedDecl *, std::string> ids;
  const FunctionDecl *function = nullptr;
  unsigned loop = 0;

  std::string location(SourceLocation loc) const {
    loc = sm.getExpansionLoc(loc);
    if (loc.isInvalid())
      return source;
    auto path = sm.getFilename(loc);
    if (auto file = sm.getFileEntryRefForID(sm.getFileID(loc))) {
      auto real = file->getFileEntry().tryGetRealPathName();
      if (!real.empty())
        path = real;
    }
    return path.str() + ":" + std::to_string(sm.getSpellingLineNumber(loc)) +
           ":" + std::to_string(sm.getSpellingColumnNumber(loc));
  }

  std::string id(const NamedDecl *d) {
    auto [it, fresh] = ids.try_emplace(d);
    if (fresh) {
      llvm::SmallString<128> usr;
      if (!index::generateUSRForDecl(d, usr))
        it->second =
            usr.str().str() + (d->isExternallyVisible() ? "" : "@tu:" + source);
    }
    return it->second;
  }

  // Recognize only the standard ownership types and explicit contracts.
  // Non-pointer records contribute by-value containment edges.
  std::string field(const FieldDecl *f) {
    if (!f || sm.isInSystemHeader(f->getLocation()))
      return {};
    auto key = id(f);
    if (!seen.insert(f).second)
      return out.fields.contains(key) ? key : "";
    auto t = f->getType().getCanonicalType();
    bool container = false;
    std::string relation = "value";
    while (auto *spec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
               t->getAsCXXRecordDecl())) {
      const auto &args = spec->getTemplateArgs();
      if (!args.size() || args[0].getKind() != TemplateArgument::Type)
        break;
      auto *tpl = spec->getSpecializedTemplate();
      auto name = tpl->getNameAsString();
      bool standard = tpl->isInStdNamespace();
      if (standard && (name == "array" || name == "vector" || name == "deque" ||
                       name == "list")) {
        container = true;
        t = args[0].getAsType().getCanonicalType();
        continue;
      }
      if ((standard && name == "shared_ptr") ||
          options.sharedTypes.contains(tpl->getQualifiedNameAsString()))
        relation = "shared";
      else if (standard && name == "weak_ptr")
        relation = "weak";
      else if (standard && name == "unique_ptr")
        relation = "unique";
      else
        break;
      t = args[0].getAsType().getCanonicalType();
      break;
    }
    if (relation == "value" && (t->isPointerType() || t->isReferenceType())) {
      t = t->getPointeeType();
      relation = "borrow";
    }
    auto *record = t->getAsCXXRecordDecl();
    if (relation != "shared" && (!record || record->isInStdNamespace()))
      return {};
    auto owner = id(f->getParent());
    auto target = record ? id(record) : "type:" + t.getAsString();
    if (key.empty() || owner.empty() || target.empty()) {
      out.unresolved.insert(location(f->getLocation()));
      return {};
    }
    out.fields[key].insert({f->getQualifiedNameAsString(),
                            location(f->getLocation()), owner, target, relation,
                            container});
    return key;
  }

  graph::FieldUse use(SourceLocation loc, const Access &a) {
    graph::FieldUse u;
    u.location = location(loc);
    u.function =
        function ? function->getQualifiedNameAsString() : "<initializer>";
    u.kind = a.kind;
    if (auto *fn = a.callee) {
      u.callee = fn->getQualifiedNameAsString();
      u.calleeId = id(fn);
      u.parameter = a.parameter;
      if (auto *method = dyn_cast<CXXMethodDecl>(fn))
        u.indirect = method->isVirtual();
    } else if (a.kind == "unknown_call")
      u.indirect = true;
    return u;
  }

  void record(const FieldDecl *f, SourceLocation loc, Access a) {
    auto key = field(f);
    if (!key.empty())
      out.uses[key].insert(use(loc, a));
  }

  void assignment(const Expr *lhs, const Expr *rhs) {
    bool empty =
        isa<CXXNullPtrLiteralExpr, GNUNullExpr>(rhs->IgnoreParenImpCasts());
    walk(lhs, Access(empty ? "write_null" : "write"));
    Access read;
    if (loop)
      read.cursor = variable(lhs);
    walk(rhs, read);
  }

  Access argument(const FunctionDecl *fn, unsigned i) {
    Access a("unknown_call");
    if (fn && i < fn->getNumParams()) {
      auto t = fn->getParamDecl(i)->getType();
      a.kind = !t->isReferenceType()                    ? "by_value"
               : t->getPointeeType().isConstQualified() ? "const_ref"
                                                        : "mutable_ref";
      a.callee = fn;
      a.parameter = static_cast<int>(i);
    }
    return a;
  }

  void call(const CallExpr *c) {
    auto *fn = c->getDirectCallee();
    unsigned skip = 0;
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(c)) {
      if (op->getOperator() == OO_Equal && op->getNumArgs() == 2) {
        assignment(op->getArg(0), op->getArg(1));
        return;
      }
      if (auto *method = dyn_cast_or_null<CXXMethodDecl>(fn);
          method && !method->isStatic() && op->getNumArgs()) {
        Access a(method->isConst() ? "read" : "mutable_receiver");
        if (op->getOperator() == OO_Arrow || op->getOperator() == OO_Star)
          a.kind = "dereference";
        a.callee = fn;
        walk(op->getArg(0), a);
        skip = 1;
      }
    } else if (auto *member = dyn_cast<CXXMemberCallExpr>(c);
               member && member->getMethodDecl() &&
               member->getImplicitObjectArgument()) {
      auto *method = member->getMethodDecl();
      Access a(method->isConst() ? "read" : "mutable_receiver");
      if (isa<CXXConversionDecl>(method))
        a.kind = "conversion";
      else if (method->getIdentifier() &&
               method->getParent()->isInStdNamespace() &&
               method->getName() == "reset")
        a.kind = "reset";
      a.callee = method;
      walk(member->getImplicitObjectArgument(), a);
    } else
      walk(c->getCallee());
    for (unsigned i = skip; i < c->getNumArgs(); ++i)
      walk(c->getArg(i), argument(fn, i - skip));
  }

  void walk(const Stmt *s, Access a = {}) {
    if (!s)
      return;
    if (auto *e = dyn_cast<Expr>(s)) {
      auto *bare = e->IgnoreParenImpCasts();
      if (bare != e)
        return walk(bare, a);
    }
    if (isa<ExprWithCleanups, MaterializeTemporaryExpr, CXXBindTemporaryExpr,
            ExplicitCastExpr>(s)) {
      for (auto *child : s->children())
        walk(child, a);
      return;
    }
    if (auto *m = dyn_cast<MemberExpr>(s)) {
      if (auto *f = dyn_cast<FieldDecl>(m->getMemberDecl())) {
        if (a.cursor && a.cursor == variable(m->getBase()))
          a.kind = "loop_step";
        record(f, m->getMemberLoc(), a);
      }
      walk(m->getBase(), Access(m->isArrow() ? "dereference" : "read"));
      return;
    }
    if (auto *ref = dyn_cast<DeclRefExpr>(s)) {
      if (auto *f = dyn_cast<FieldDecl>(ref->getDecl()))
        record(f, ref->getLocation(), Access("member_pointer"));
      auto *p = dyn_cast<ParmVarDecl>(ref->getDecl());
      if (function && p && p->getDeclContext() == function &&
          p->getType()->isReferenceType() &&
          !p->getType()->getPointeeType().isConstQualified() &&
          !id(function).empty())
        out.effects[{id(function), p->getFunctionScopeIndex()}].insert(
            use(ref->getLocation(), a));
      return;
    }
    if (auto *op = dyn_cast<BinaryOperator>(s);
        op && op->getOpcode() == BO_Assign)
      return assignment(op->getLHS(), op->getRHS());
    if (auto *op = dyn_cast<UnaryOperator>(s)) {
      if (op->getOpcode() == UO_AddrOf)
        return walk(op->getSubExpr(), Access("address"));
      if (op->getOpcode() == UO_Deref)
        return walk(op->getSubExpr(), Access("dereference"));
    }
    if (auto *c = dyn_cast<CallExpr>(s))
      return call(c);
    if (auto *c = dyn_cast<CXXConstructExpr>(s)) {
      for (unsigned i = 0; i < c->getNumArgs(); ++i) {
        auto access = argument(c->getConstructor(), i);
        access.cursor = a.cursor;
        walk(c->getArg(i), access);
      }
      return;
    }
    if (auto *d = dyn_cast<DeclStmt>(s)) {
      for (auto *decl : d->decls())
        visit(decl);
      return;
    }
    if (auto *l = dyn_cast<LambdaExpr>(s)) {
      for (auto *init : l->capture_inits())
        walk(init);
      visit(l->getCallOperator());
      if (auto *tpl = l->getCallOperator()->getDescribedFunctionTemplate())
        visit(tpl);
      return;
    }
    if (isa<CXXDependentScopeMemberExpr, UnresolvedMemberExpr>(s))
      out.unresolved.insert(location(s->getBeginLoc()));
    bool nested = isa<ForStmt, WhileStmt, DoStmt, CXXForRangeStmt>(s);
    loop += nested;
    for (auto *child : s->children())
      walk(child);
    loop -= nested;
  }

  void visit(const Decl *d) {
    if (!d || sm.isInSystemHeader(d->getLocation()))
      return;
    if (auto *f = dyn_cast<FieldDecl>(d)) {
      if (seen.contains(f) && !f->hasInClassInitializer())
        return;
      field(f);
      if (auto *init = f->getInClassInitializer()) {
        record(f, init->getExprLoc(), Access("initialize"));
        walk(init);
      }
      return;
    }
    if (!seen.insert(d).second)
      return;
    if (auto *t = dyn_cast<FunctionTemplateDecl>(d)) {
      visit(t->getTemplatedDecl());
      for (auto *spec : t->specializations())
        visit(spec);
    } else if (auto *t = dyn_cast<ClassTemplateDecl>(d)) {
      visit(t->getTemplatedDecl());
      for (auto *spec : t->specializations())
        visit(spec);
    } else if (auto *fn = dyn_cast<FunctionDecl>(d)) {
      if (fn->isImplicit() || !fn->doesThisDeclarationHaveABody())
        return;
      auto *saved = function;
      auto outerLoop = loop;
      function = fn;
      loop = 0;
      if (!id(fn).empty())
        out.bodies[id(fn)].insert(location(fn->getLocation()));
      if (auto *ctor = dyn_cast<CXXConstructorDecl>(fn))
        for (auto *init : ctor->inits()) {
          if (init->isWritten() && init->isMemberInitializer())
            record(init->getMember(), init->getSourceLocation(),
                   Access("initialize"));
          if (init->isWritten())
            walk(init->getInit());
        }
      walk(fn->getBody());
      function = saved;
      loop = outerLoop;
    } else if (auto *v = dyn_cast<VarDecl>(d)) {
      auto t = v->getType();
      walk(v->getInit(), Access(t->isReferenceType() &&
                                        !t->getPointeeType().isConstQualified()
                                    ? "mutable_alias"
                                    : "read"));
    } else if (isa<NamespaceDecl, TranslationUnitDecl, LinkageSpecDecl,
                   CXXRecordDecl, ExportDecl>(d)) {
      for (auto *child : cast<DeclContext>(d)->decls())
        visit(child);
    }
  }

public:
  Index(ASTContext &ctx, const Options &options, const std::string &source,
        graph::FieldAudit &out)
      : sm(ctx.getSourceManager()), options(options), source(source), out(out) {
    visit(ctx.getTranslationUnitDecl());
  }
};
} // namespace

void auditFields(clang::ASTContext &ctx, const Options &options,
                 const std::string &source, graph::FieldAudit &out) {
  Index index(ctx, options, source, out);
}
} // namespace lifegraph::core
