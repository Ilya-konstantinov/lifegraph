#include "snapshot.hpp"
#include "fields.hpp"
#include <algorithm>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <map>

namespace lifegraph::core {
namespace {
using namespace clang;
using graph::Relation;
const Expr *strip(const Expr *e) {
  return e ? e->IgnoreUnlessSpelledInSource() : nullptr;
}
bool standard(const FunctionDecl *fn, llvm::StringRef name) {
  if (auto *method = dyn_cast_or_null<CXXMethodDecl>(fn))
    return method->getParent()->isInStdNamespace() && fn->getIdentifier() &&
           fn->getName() == name;
  return fn && fn->isInStdNamespace() && fn->getIdentifier() &&
         fn->getName() == name;
}
std::optional<Relation> handle(QualType t) {
  if (t->isPointerType())
    return Relation::Borrow;
  auto *r = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      t->getAsCXXRecordDecl());
  if (!r || !r->isInStdNamespace())
    return {};
  if (r->getName() == "shared_ptr")
    return Relation::Shared;
  if (r->getName() == "weak_ptr")
    return Relation::Weak;
  return {};
}
bool plain(QualType t) {
  if (t->isArithmeticType())
    return true;
  auto *r = t->getAsCXXRecordDecl();
  if (!r || !r->hasDefinition() || !r->isAggregate() || r->isUnion() ||
      r->getNumBases() || r->hasUserDeclaredDestructor())
    return false;
  for (auto *f : r->fields())
    if (f->hasInClassInitializer() ||
        (!handle(f->getType()) && !f->getType()->isArithmeticType()))
      return false;
  return true;
}
struct Local {
  std::string object;
  Relation kind;
  bool root;
};
class Capture {
  graph::Snapshot result;
  // A local vector is an external owner. An explicit application root
  // lets a caller separate storage membership from logical reachability.
  std::map<const ValueDecl *, std::vector<std::string>> vectors;
  std::map<const ValueDecl *, Local> locals;
  std::map<std::pair<std::string, std::string>, graph::Edge> edges;
  Local *local(const Expr *expr) {
    const auto *ref = dyn_cast_or_null<DeclRefExpr>(strip(expr));
    if (!ref)
      return nullptr;
    auto it = locals.find(ref->getDecl());
    return it == locals.end() ? nullptr : &it->second;
  }
  std::optional<std::string> value(const Expr *expr) {
    auto *e = strip(expr);
    if (!e)
      return {};
    if (isa<CXXNullPtrLiteralExpr>(e))
      return std::string{};
    if (auto *l = local(e))
      return l->object;
    if (auto *c = dyn_cast<CXXMemberCallExpr>(e);
        c && c->getNumArgs() == 0 && standard(c->getMethodDecl(), "get")) {
      if (auto *l = local(c->getImplicitObjectArgument()))
        return l->object;
    }
    if (auto *ctor = dyn_cast<CXXConstructExpr>(e);
        ctor && handle(ctor->getType())) {
      if (!ctor->getNumArgs())
        return std::string{};
      if (ctor->getNumArgs() == 1 &&
          !ctor->getArg(0)->getType()->isPointerType())
        return value(ctor->getArg(0));
    }
    return {};
  }
  bool declare(const VarDecl *v) {
    if (!v || !v->hasLocalStorage() || !v->getIdentifier() || !v->hasInit())
      return false;
    if (auto *r = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
            v->getType()->getAsCXXRecordDecl());
        r && r->isInStdNamespace() && r->getName() == "vector" &&
        r->getTemplateArgs().size() &&
        r->getTemplateArgs()[0].getKind() == TemplateArgument::Type &&
        handle(r->getTemplateArgs()[0].getAsType()) == Relation::Shared) {
      auto *init =
          dyn_cast<CXXConstructExpr>(v->getInit()->IgnoreParenImpCasts());
      if (!init || init->getNumArgs() || v->hasAttr<AnnotateAttr>())
        return false;
      vectors.try_emplace(v);
      return true;
    }
    auto kind = handle(v->getType());
    if (!kind)
      return false;
    bool root = false;
    for (auto *a : v->specific_attrs<AnnotateAttr>())
      root |= a->getAnnotation() == "lifegraph.root";
    result.explicitRoots |= root;
    auto *init = strip(v->getInit());
    if (auto *c = dyn_cast_or_null<CallExpr>(init);
        c && standard(c->getDirectCallee(), "make_shared") &&
        !c->getNumArgs() && *kind == Relation::Shared) {
      auto *spec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
          c->getType()->getAsCXXRecordDecl());
      if (!spec || !plain(spec->getTemplateArgs()[0].getAsType()))
        return false;
      auto name = v->getNameAsString();
      result.objects.push_back(name);
      result.makeShared.push_back(name);
      locals.emplace(v, Local{name, *kind, root});
      return true;
    }
    if (*kind == Relation::Shared && init && init->getType()->isPointerType())
      return false;
    auto target = value(init);
    if (!target)
      return false;
    locals.emplace(v, Local{*target, *kind, root});
    return true;
  }
  bool store(const Expr *lhs, const std::string &target) {
    if (auto *l = local(lhs)) {
      l->object = target;
      return true;
    }
    auto *m = dyn_cast_or_null<MemberExpr>(strip(lhs));
    if (!m || !m->isArrow())
      return false;
    auto *f = dyn_cast<FieldDecl>(m->getMemberDecl());
    if (!f)
      return false;
    auto kind = handle(f->getType());
    auto *base = strip(m->getBase());
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(base);
        op && op->getOperator() == OO_Arrow)
      base = op->getArg(0);
    auto *l = local(base);
    if (!kind || !l || l->kind != Relation::Shared || l->object.empty())
      return false;
    auto key = std::pair{l->object, site(f)};
    if (target.empty())
      edges.erase(key);
    else
      edges[key] = {l->object, target, f->getNameAsString(), key.second, *kind};
    return true;
  }
  bool step(const Stmt *stmt) {
    if (auto *d = dyn_cast<DeclStmt>(stmt))
      return d->isSingleDecl() &&
             declare(dyn_cast<VarDecl>(d->getSingleDecl()));
    auto *e = strip(dyn_cast<Expr>(stmt));
    if (!e)
      return false;
    if (auto *call = dyn_cast<CXXMemberCallExpr>(e);
        call && standard(call->getMethodDecl(), "reset") && !call->getNumArgs())
      return store(call->getImplicitObjectArgument(), {});
    if (auto *c = dyn_cast<CXXMemberCallExpr>(e)) {
      auto *ref =
          dyn_cast_or_null<DeclRefExpr>(strip(c->getImplicitObjectArgument()));
      if (!ref || !vectors.contains(ref->getDecl()))
        return false;
      auto &values = vectors.at(ref->getDecl());
      if (standard(c->getMethodDecl(), "clear") && !c->getNumArgs()) {
        values.clear();
        return true;
      }
      if (standard(c->getMethodDecl(), "push_back") && c->getNumArgs() == 1) {
        auto *arg = local(c->getArg(0));
        if (!arg || arg->kind != Relation::Shared)
          return false;
        if (!arg->object.empty())
          values.push_back(arg->object);
        return true;
      }
      return false;
    }
    const Expr *lhs = nullptr, *rhs = nullptr;
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
        op && op->getOperator() == OO_Equal && op->getNumArgs() == 2) {
      lhs = op->getArg(0);
      rhs = op->getArg(1);
    } else if (auto *b = dyn_cast<BinaryOperator>(e);
               b && b->getOpcode() == BO_Assign) {
      lhs = b->getLHS();
      rhs = b->getRHS();
    } else
      return false;
    auto target = value(rhs);
    return target && store(lhs, *target);
  }

public:
  std::optional<graph::Snapshot> run(const CompoundStmt *body) {
    for (auto *s : body->body())
      if (!step(s))
        return {};
    if (result.objects.empty())
      return {};
    for (const auto &[_, v] : locals) {
      if (v.object.empty())
        continue;
      if (v.kind == Relation::Shared)
        result.owners.push_back(v.object);
      if (v.kind == Relation::Weak)
        result.weakObservers.push_back(v.object);
      if (!result.explicitRoots || v.root)
        result.roots.push_back(v.object);
    }
    for (const auto &[_, members] : vectors) {
      result.owners.insert(result.owners.end(), members.begin(), members.end());
      if (!result.explicitRoots)
        result.roots.insert(result.roots.end(), members.begin(), members.end());
    }
    for (auto &[_, edge] : edges)
      result.edges.push_back(std::move(edge));
    for (auto *v : {&result.owners, &result.roots, &result.weakObservers})
      std::sort(v->begin(), v->end());
    return std::move(result);
  }
};
} // namespace
std::optional<graph::Snapshot> snapshot(const clang::FunctionDecl *fn,
                                        const std::string &id,
                                        const std::string &location) {
  if (fn->getNumParams() || !fn->getReturnType()->isVoidType() ||
      llvm::isa<clang::CXXMethodDecl>(fn))
    return {};
  auto *body = llvm::dyn_cast_or_null<clang::CompoundStmt>(fn->getBody());
  if (!body)
    return {};
  auto result = Capture{}.run(body);
  if (result) {
    result->function = id;
    result->location = location;
  }
  return result;
}
} // namespace lifegraph::core
