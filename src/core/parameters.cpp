#include "parameters.hpp"
#include "copy_audit.hpp"
#include <algorithm>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>

namespace lifegraph::core {
bool sharedHandle(clang::QualType t, const Options &options) {
  using namespace clang;
  if (t.isNull() || t->isDependentType())
    return false;
  auto *r = t.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  auto *s = dyn_cast_or_null<ClassTemplateSpecializationDecl>(r);
  if (!s)
    return false;
  auto *tpl = s->getSpecializedTemplate();
  return (tpl->isInStdNamespace() && tpl->getName() == "shared_ptr") ||
         (!options.sharedTypes.empty() &&
          options.sharedTypes.contains(tpl->getQualifiedNameAsString()));
}
namespace {
using namespace clang;
using graph::Parameter;

bool indirect(const FunctionDecl *fn) {
  auto *method = dyn_cast_or_null<CXXMethodDecl>(fn);
  return !fn || (method && method->isVirtual());
}

bool moved(const CallExpr *call) {
  auto *fn = call->getDirectCallee();
  return fn && fn->isInStdNamespace() && fn->getIdentifier() &&
         (fn->getName() == "move" || fn->getName() == "forward");
}

bool wrapper(const Stmt *s) {
  return isa<ParenExpr, ImplicitCastExpr, MaterializeTemporaryExpr,
             CXXBindTemporaryExpr, ExprWithCleanups>(s);
}

const Expr *argument(const Expr *e) {
  while (true) {
    if (wrapper(e))
      e = cast<Expr>(*e->child_begin());
    else if (auto *c = dyn_cast<CXXConstructExpr>(e);
             c && c->getConstructor()->isCopyConstructor())
      e = c->getArg(0);
    else
      return e;
  }
}

// Overloaded member operators have an extra object argument in Clang.
unsigned offset(const CallExpr *call) {
  auto *method = dyn_cast_or_null<CXXMethodDecl>(call->getDirectCallee());
  return isa<CXXOperatorCallExpr>(call) && method && !method->isStatic();
}

class Scan {
  ASTContext &ctx;
  const Options &options;
  const std::string &source;
  graph::ParameterFacts &facts;
  std::map<const ParmVarDecl *, Parameter *> tracked;
  std::vector<const Stmt *> path;
  std::map<const FunctionDecl *, std::string> ids;

  std::string location(SourceLocation loc) const {
    return ctx.getSourceManager().getExpansionLoc(loc).printToString(
        ctx.getSourceManager());
  }
  std::string id(const FunctionDecl *fn) {
    fn = fn->getCanonicalDecl();
    auto [it, fresh] = ids.try_emplace(fn);
    if (fresh) {
      llvm::SmallString<128> usr;
      if (!index::generateUSRForDecl(fn, usr)) {
        it->second = usr.str().str();
        if (!fn->isExternallyVisible())
          it->second += "@tu:" + source;
      }
    }
    return it->second;
  }
  CopyScan copies;
  bool shared(QualType t) const { return sharedHandle(t, options); }
  void hazard(const std::string &reason, const Stmt *s) {
    for (auto &[_, p] : tracked) {
      p->hazards.insert(reason);
      p->uses.emplace(location(s->getBeginLoc()), reason);
    }
  }

  // Follow the single expression containing this reference outwards. An
  // unrecognized parent is a barrier: a pointer, reference or handle may
  // leave the function even if its next syntactic use looks harmless.
  void use(const DeclRefExpr *ref, Parameter &p) {
    auto site = location(ref->getLocation());
    auto reject = [&](std::string reason) {
      p.blockers.insert(reason);
      p.uses.emplace(site, reason);
    };
    auto observe = [&](std::string what, bool nullable = false) {
      p.observes = true;
      p.nullable |= nullable;
      p.uses.emplace(site, what);
    };
    if (std::any_of(path.begin(), path.end(),
                    [](auto *s) { return isa<LambdaExpr, BlockExpr>(s); }))
      return reject("capture");
    enum { Handle, Pointer, Object } mode = Handle;
    bool copy = false, get = false;
    const Stmt *child = ref;
    for (auto it = path.rbegin(); it != path.rend(); child = *it++) {
      auto *s = *it;
      if (auto *cast = dyn_cast<ImplicitCastExpr>(s); cast && mode != Handle) {
        if (cast->getCastKind() == CK_PointerToBoolean)
          return observe("null_check", true);
        if (cast->getCastKind() == CK_LValueToRValue &&
            (cast->getType()->isArithmeticType() ||
             cast->getType()->isEnumeralType()))
          return observe("read");
      }
      if (wrapper(s))
        continue;
      if (auto *c = dyn_cast<CXXConstructExpr>(s);
          c && mode == Handle && c->getConstructor()->isCopyConstructor() &&
          shared(c->getType())) {
        copy = true;
        continue;
      }
      if (auto *m = dyn_cast<MemberExpr>(s)) {
        if (isa<CXXMethodDecl>(m->getMemberDecl()))
          continue;
        if (mode == Handle)
          return reject("handle_member");
        mode = Object;
        continue;
      }
      if (auto *u = dyn_cast<UnaryOperator>(s);
          u && u->getOpcode() == UO_Deref && mode == Pointer) {
        mode = Object;
        continue;
      }
      if (auto *b = dyn_cast<BinaryOperator>(s);
          b && b->isEqualityOp() && mode == Pointer) {
        auto *other = b->getLHS() == child ? b->getRHS() : b->getLHS();
        if (other->isNullPointerConstant(ctx,
                                         Expr::NPC_ValueDependentIsNotNull))
          return observe("null_check", true);
      }
      auto *call = dyn_cast<CallExpr>(s);
      if (!call)
        break;
      auto *fn = call->getDirectCallee();
      if (indirect(fn))
        return reject("indirect_or_virtual");
      if (mode != Handle) {
        if (auto *member = dyn_cast<CXXMemberCallExpr>(call);
            member && member->getCallee() == child && member->getMethodDecl()) {
          // A method acts on the pointee, even when it mutates it. A
          // returned reference or pointer may outlive this particular owner.
          if (fn->getReturnType()->isReferenceType() ||
              fn->getReturnType()->isPointerType())
            p.hazards.insert("borrowed_method_result");
          if (shared(fn->getReturnType()))
            return reject("owner_returning_method");
          if (!member->getMethodDecl()->isConst()) {
            p.hazards.insert("mutable_receiver");
            return observe("mutable_method_check_effects");
          }
          return observe("const_method_check_effects");
        }
        break;
      }
      if (auto *member = dyn_cast<CXXMemberCallExpr>(call);
          member && member->getCallee() == child) {
        auto *method = member->getMethodDecl();
        if (!method || !method->isConst() || copy)
          return reject("handle_mutation");
        if (isa<CXXConversionDecl>(method) &&
            method->getReturnType()->isBooleanType())
          return observe("null_check", true);
        if (!method->getIdentifier() || method->getName() != "get" ||
            call->getNumArgs() || !method->getReturnType()->isPointerType())
          return reject("handle_operation");
        get = true;
        mode = Pointer;
        continue;
      }
      if (auto *op = dyn_cast<CXXOperatorCallExpr>(call);
          op && op->getNumArgs() == 1 && !copy &&
          (op->getOperator() == OO_Arrow || op->getOperator() == OO_Star)) {
        auto *method = dyn_cast<CXXMethodDecl>(fn);
        if (!method || !method->isConst())
          return reject("handle_mutation");
        mode = op->getOperator() == OO_Arrow ? Pointer : Object;
        continue;
      }
      if (auto *op = dyn_cast<CXXOperatorCallExpr>(call);
          op && op->getNumArgs() == 2 && fn->isInStdNamespace() &&
          (op->getOperator() == OO_EqualEqual ||
           op->getOperator() == OO_ExclaimEqual)) {
        const auto *other = op->getArg(op->getArg(0) == child ? 1 : 0);
        if (other->isNullPointerConstant(ctx,
                                         Expr::NPC_ValueDependentIsNotNull))
          return observe("null_check", true);
      }
      if (moved(call))
        return reject("move");
      for (unsigned i = offset(call); i < call->getNumArgs(); ++i) {
        if (call->getArg(i) != child)
          continue;
        auto index = i - offset(call);
        if (index >= fn->getNumParams() ||
            !shared(fn->getParamDecl(index)->getType()) || id(fn).empty())
          return reject("unresolved_argument");
        p.forwards.emplace(id(fn), index);
        p.uses.emplace(site, "forward");
        return;
      }
      break;
    }
    reject(get              ? "get_escape"
           : mode == Handle ? "handle_escape"
                            : "pointee_escape_or_write");
  }

  std::string origin(const Expr *e) const {
    e = argument(e);
    if (auto *c = dyn_cast<CXXConstructExpr>(e);
        c && c->getConstructor()->isMoveConstructor()) {
      if (auto *call = dyn_cast<CallExpr>(argument(c->getArg(0)));
          call && moved(call))
        return "possible_last_owner_move";
      return "possible_last_owner";
    }
    if (auto *ref = dyn_cast<DeclRefExpr>(e)) {
      auto *v = dyn_cast<VarDecl>(ref->getDecl());
      if (!v || !v->hasLocalStorage())
        return "nonlocal_owner";
      if (v->getType()->isReferenceType() && !isa<ParmVarDecl>(v))
        return "aliased_owner";
      return isa<ParmVarDecl>(v) ? "parameter" : "local";
    }
    if (isa<MemberExpr>(e))
      return "member_owner";
    if (auto *call = dyn_cast<CallExpr>(e); call && moved(call))
      return "possible_last_owner_move";
    return "possible_last_owner";
  }

  template <typename Call>
  bool arguments(const FunctionDecl *fn, const Call *call, unsigned skip) {
    bool found = false;
    for (unsigned i = 0;
         i < fn->getNumParams() && i + skip < call->getNumArgs(); ++i) {
      auto t = fn->getParamDecl(i)->getType();
      if (!shared(t))
        continue;
      found = true;
      auto *arg = call->getArg(i + skip);
      if (!id(fn).empty()) {
        auto from = origin(arg);
        // Evaluating another argument may invalidate the selected owner.
        for (unsigned j = 0; j < call->getNumArgs(); ++j)
          if (j != i + skip && argument(call->getArg(j))->HasSideEffects(ctx))
            from = "argument_effect";
        facts.calls[{id(fn), i}].emplace(location(call->getBeginLoc()), from);
      }
      if (t->isReferenceType() && !t.getNonReferenceType().isConstQualified())
        hazard("mutable_owner_argument", call);
    }
    return found;
  }

  void walk(const Stmt *s) {
    if (!s)
      return;
    copies.enter(s, path);
    if (auto *ref = dyn_cast<DeclRefExpr>(s))
      if (auto *param = dyn_cast<ParmVarDecl>(ref->getDecl()))
        if (auto it = tracked.find(param); it != tracked.end())
          use(ref, *it->second);
    if (auto *call = dyn_cast<CallExpr>(s)) {
      auto *fn = call->getDirectCallee();
      if (indirect(fn))
        hazard("indirect_or_virtual_effect", s);
      if (fn && !arguments(fn, call, offset(call)) && !tracked.empty()) {
        if (auto *member = dyn_cast<CXXMemberCallExpr>(call)) {
          auto *method = member->getMethodDecl();
          if (!method || !method->isConst())
            hazard("mutable_call", s);
          else if (method->getIdentifier() &&
                   (method->getName() == "use_count" ||
                    method->getName() == "unique"))
            hazard("owner_count_observed", s);
        } else if (!isa<CXXOperatorCallExpr>(call))
          hazard("other_call_effect", s);
      }
    } else if (auto *c = dyn_cast<CXXConstructExpr>(s)) {
      if (!c->getConstructor()->isCopyOrMoveConstructor())
        arguments(c->getConstructor(), c, 0);
    } else if (isa<CoroutineBodyStmt, GCCAsmStmt, MSAsmStmt>(s))
      hazard("unsupported_effect", s);
    const FunctionDecl *target = nullptr;
    if (auto *ref = dyn_cast<DeclRefExpr>(s))
      target = dyn_cast<FunctionDecl>(ref->getDecl());
    if (auto *m = dyn_cast<MemberExpr>(s))
      target = dyn_cast<FunctionDecl>(m->getMemberDecl());
    if (target &&
        !ctx.getSourceManager().isInSystemHeader(target->getLocation())) {
      auto it = path.rbegin();
      while (it != path.rend() && wrapper(*it))
        ++it;
      auto *call = it == path.rend() ? nullptr : dyn_cast<CallExpr>(*it);
      if (!call || call->getDirectCallee() != target)
        for (auto *p : target->parameters())
          if (shared(p->getType()))
            facts.addressed.insert(id(target));
    }
    path.push_back(s);
    for (auto *child : s->children())
      walk(child);
    path.pop_back();
    copies.leave(s);
  }

  void function(const FunctionDecl *fn) {
    for (unsigned i = 0; i < fn->getNumParams(); ++i) {
      auto *arg = fn->getParamDecl(i);
      auto t = arg->getType().getCanonicalType();
      if (!shared(t) || id(fn).empty())
        continue;
      auto &p = facts.definitions[{id(fn), i}];
      tracked.emplace(arg, &p);
      p.location = location(arg->getLocation());
      p.name = fn->getQualifiedNameAsString();
      p.parameter = arg->getNameAsString();
      p.type = arg->getType().getAsString();
      p.passing = !t->isReferenceType()                        ? "value"
                  : t->isRValueReferenceType()                 ? "&&"
                  : t.getNonReferenceType().isConstQualified() ? "const&"
                                                               : "&";
      if (p.passing == "&" || p.passing == "&&")
        p.blockers.insert("mutable_or_rvalue_reference");
      if (t.getNonReferenceType().isVolatileQualified())
        p.blockers.insert("volatile");
      if (indirect(fn))
        p.blockers.insert("virtual");
      if (arg->hasDefaultArg())
        p.hazards.insert("default_argument");
    }
    for (auto &[arg, _] : tracked)
      if (arg->getType()->isReferenceType() &&
          !arg->getType().getNonReferenceType().isConstQualified())
        hazard("mutable_owner_argument", fn->getBody());
    if (auto *ctor = dyn_cast<CXXConstructorDecl>(fn))
      for (auto *init : ctor->inits())
        walk(init->getInit());
    copies.begin(fn, id(fn));
    for (auto &[arg, param] : tracked)
      if (copies.observesType(arg))
        param->blockers.insert("handle_type_observed");
    walk(fn->getBody());
    copies.begin(nullptr, {});
    tracked.clear();
  }

public:
  Scan(ASTContext &ctx, const Options &options, const std::string &source,
       graph::ParameterFacts &facts, graph::CopyAudit &audit)
      : ctx(ctx), options(options), source(source), facts(facts),
        copies(options, audit) {}
  void visit(const DeclContext *dc) {
    for (auto *d : dc->decls()) {
      if (d->isImplicit() ||
          ctx.getSourceManager().isInSystemHeader(d->getLocation()))
        continue;
      if (isa<NamespaceDecl, LinkageSpecDecl>(d))
        visit(cast<DeclContext>(d));
      else if (auto *r = dyn_cast<CXXRecordDecl>(d);
               r && r->isThisDeclarationADefinition() &&
               !r->isDependentContext() && !r->isLambda() &&
               !isa<ClassTemplateSpecializationDecl>(r))
        visit(r);
      else if (auto *fn = dyn_cast<FunctionDecl>(d);
               fn && fn->doesThisDeclarationHaveABody() &&
               !fn->isDependentContext() &&
               fn->getTemplatedKind() == FunctionDecl::TK_NonTemplate)
        function(fn);
      else if (auto *v = dyn_cast<VarDecl>(d);
               v && !v->getType()->isDependentType())
        walk(v->getInit());
    }
  }
};
} // namespace
void parameterFacts(clang::ASTContext &ctx, const Options &options,
                    const std::string &source, graph::ParameterFacts &facts,
                    graph::CopyAudit &copies) {
  Scan(ctx, options, source, facts, copies).visit(ctx.getTranslationUnitDecl());
}
} // namespace lifegraph::core
