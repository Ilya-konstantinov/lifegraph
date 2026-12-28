#include "manual.hpp"

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclFriend.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>

#include <unordered_map>

namespace lifegraph::core {
namespace {
using namespace clang;
using namespace graph;

std::string identity(const NamedDecl *d, const std::string &source) {
  llvm::SmallString<128> usr;
  if (index::generateUSRForDecl(d, usr))
    return {};
  return usr.str().str() + (d->isExternallyVisible() ? "" : "@tu:" + source);
}

const Expr *strip(const Expr *e) {
  while (e) {
    e = e->IgnoreParenImpCasts();
    if (auto *c = dyn_cast<ExprWithCleanups>(e))
      e = c->getSubExpr();
    else if (auto *d = dyn_cast<CXXDefaultInitExpr>(e))
      e = d->getExpr();
    else if (auto *list = dyn_cast<InitListExpr>(e);
             list && list->getNumInits() == 1)
      e = list->getInit(0);
    else
      break;
  }
  return e;
}

std::string role(const CXXMethodDecl *m) {
  if (auto *c = dyn_cast<CXXConstructorDecl>(m)) {
    if (c->isCopyConstructor())
      return "copy_ctor";
    if (c->isMoveConstructor())
      return "move_ctor";
    return "ctor";
  }
  if (m->isCopyAssignmentOperator())
    return "copy_assign";
  if (m->isMoveAssignmentOperator())
    return "move_assign";
  return isa<CXXDestructorDecl>(m) ? "dtor" : "method";
}

struct Reference {
  const FieldDecl *field = nullptr;
  std::string via;
};
using Fields = std::unordered_map<const FieldDecl *, std::string>;

struct Body {
  ASTContext &ctx;
  const Fields &fields;
  std::vector<ManualEvent> events;
  std::unordered_map<const VarDecl *, Reference> aliases;
  bool bypass = false;

  Reference ref(const Expr *e) const {
    e = strip(e);
    if (auto *m = dyn_cast_or_null<MemberExpr>(e)) {
      auto *f = dyn_cast<FieldDecl>(m->getMemberDecl());
      if (fields.contains(f))
        return {f, isa<CXXThisExpr>(strip(m->getBase())) ? "this" : "other"};
    }
    if (auto *d = dyn_cast_or_null<DeclRefExpr>(e)) {
      auto it = aliases.find(dyn_cast<VarDecl>(d->getDecl()));
      if (it != aliases.end())
        return it->second;
    }
    return {};
  }

  void emit(Reference r, SourceLocation loc, std::string path, std::string kind,
            std::string value = {}) {
    auto &sm = ctx.getSourceManager();
    events.push_back({fields.at(r.field), kind, value,
                      sm.getExpansionLoc(loc).printToString(sm), path, r.via});
  }

  std::string value(const FieldDecl *f, const Expr *e) const {
    e = strip(e);
    if (!e || e->isValueDependent())
      return "unknown";
    if (auto *a = dyn_cast<CXXNewExpr>(e)) {
      if (!a->getOperatorNew() || a->getNumPlacementArgs() ||
          a->shouldNullCheckAllocation() || a->isGlobalNew() ||
          !ctx.hasSameUnqualifiedType(a->getAllocatedType(),
                                      f->getType()->getPointeeType()))
        return "unsupported_new";
      return a->isArray() ? "new[]" : "new";
    }
    if (isa<ImplicitValueInitExpr, CXXScalarValueInitExpr>(e) ||
        e->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull))
      return "null";
    if (auto *list = dyn_cast<InitListExpr>(e); list && !list->getNumInits())
      return "null";
    if (auto *c = dyn_cast<ConditionalOperator>(e)) {
      auto left = value(f, c->getTrueExpr()),
           right = value(f, c->getFalseExpr());
      if (left.find("new") != std::string::npos ||
          right.find("new") != std::string::npos)
        return "conditional_new";
    }
    return "unknown";
  }

  void initializers(const CXXConstructorDecl *ctor) {
    std::set<const FieldDecl *> seen;
    for (auto *init : ctor->inits()) {
      auto *e = strip(init->getInit());
      auto *f = init->getMember();
      if (fields.contains(f)) {
        seen.insert(f);
        auto loc = e && e->getExprLoc().isValid() ? e->getExprLoc()
                                                  : init->getSourceLocation();
        emit({f, "this"}, loc, "direct",
             init->isInClassMemberInitializer() ? "default_init" : "init",
             value(f, e));
      }
      visit(e, "initializer");
    }
    for (auto *f : ctor->getParent()->fields())
      if (fields.contains(f) && !seen.contains(f))
        emit({f, "this"}, ctor->getLocation(), "direct", "init",
             ctor->isDelegatingConstructor() ? "delegated" : "omitted");
  }

  // The only nontrivial control pattern discharged here is if (p) delete p.
  // Never infer dominance from line order or from an individual CFG sample.
  bool guardedDelete(const IfStmt *s) const {
    if (s->getElse() || s->getInit() || s->getConditionVariable())
      return false;
    auto r = ref(s->getCond());
    auto *then = s->getThen();
    if (auto *compound = dyn_cast<CompoundStmt>(then);
        compound && compound->size() == 1)
      then = *compound->body_begin();
    auto *del = dyn_cast<CXXDeleteExpr>(then);
    if (!del || r.via != "this")
      return false;
    auto arg = ref(del->getArgument());
    return arg.field == r.field && arg.via == "this";
  }

  void visit(const Stmt *s, std::string path, std::string use = "escape") {
    if (!s)
      return;
    if (auto *e = dyn_cast<Expr>(s)) {
      // Loading a scalar through *p does not expose the pointer itself.
      if (auto *cast = dyn_cast<ImplicitCastExpr>(e);
          cast && cast->getCastKind() == CK_LValueToRValue &&
          e->getType()->isArithmeticType())
        if (auto *u = dyn_cast<UnaryOperator>(strip(cast->getSubExpr()));
            u && u->getOpcode() == UO_Deref)
          return visit(u->getSubExpr(), path, "dereference");
      auto *x = strip(e);
      if (x != e)
        return visit(x, path, use);
      if (auto *d = dyn_cast<DeclRefExpr>(e)) {
        auto *f = dyn_cast<FieldDecl>(d->getDecl());
        if (fields.contains(f))
          return emit({f, "member_pointer"}, e->getExprLoc(), path, "address");
      }
      auto r = ref(e);
      if (r.field) {
        emit(r, e->getExprLoc(), path, use);
        if (r.via == "other")
          visit(cast<MemberExpr>(e)->getBase(), path, "read");
        return;
      }
    }
    if (isa<ReturnStmt, GotoStmt, IndirectGotoStmt, CXXThrowExpr, CXXTryStmt,
            AsmStmt>(s))
      bypass = true;
    if (isa<CompoundStmt>(s)) {
      for (auto *child : s->children())
        visit(child, path);
      return;
    }
    if (auto *branch = dyn_cast<IfStmt>(s)) {
      visit(branch->getInit(), "conditional");
      visit(branch->getConditionVariableDeclStmt(), "conditional");
      visit(branch->getCond(), path, "test");
      visit(branch->getThen(), path == "direct" && guardedDelete(branch)
                                   ? "nonnull_guard"
                                   : "conditional");
      visit(branch->getElse(), "conditional");
      return;
    }
    if (auto *decl = dyn_cast<DeclStmt>(s)) {
      for (auto *d : decl->decls()) {
        auto *v = dyn_cast<VarDecl>(d);
        if (!v || !v->hasInit())
          continue;
        auto r = ref(v->getInit());
        if (r.field && v->hasLocalStorage() && v->getType()->isPointerType()) {
          emit(r, v->getLocation(), path, "local_alias", v->getNameAsString());
          aliases[v] = {r.field, "local:" + v->getNameAsString()};
        } else {
          visit(v->getInit(), "expression");
        }
      }
      return;
    }
    if (auto *del = dyn_cast<CXXDeleteExpr>(s)) {
      auto r = ref(del->getArgument());
      if (r.field)
        emit(r, del->getExprLoc(), path, "release",
             del->isGlobalDelete() ? "global_delete"
             : del->isArrayForm()  ? "delete[]"
                                   : "delete");
      else
        visit(del->getArgument(), "expression");
      return;
    }
    if (auto *op = dyn_cast<BinaryOperator>(s)) {
      auto lhs = ref(op->getLHS());
      if (lhs.field && op->isAssignmentOp()) {
        emit(lhs, op->getExprLoc(), path, "write",
             op->getOpcode() == BO_Assign ? value(lhs.field, op->getRHS())
                                          : "mutation");
        visit(op->getRHS(), "expression");
        return;
      }
      auto comparison = op->isComparisonOp() || op->isLogicalOp();
      visit(op->getLHS(), "expression", comparison ? "test" : "escape");
      visit(op->getRHS(), op->isLogicalOp() ? "conditional" : "expression",
            comparison ? "test" : "escape");
      return;
    }
    if (auto *u = dyn_cast<UnaryOperator>(s)) {
      if (u->isIncrementDecrementOp()) {
        auto r = ref(u->getSubExpr());
        if (r.field)
          return emit(r, u->getExprLoc(), path, "write", "mutation");
      }
      visit(u->getSubExpr(), "expression",
            u->getOpcode() == UO_LNot     ? "test"
            : u->getOpcode() == UO_AddrOf ? "address"
                                          : "escape");
      return;
    }
    if (auto *m = dyn_cast<MemberExpr>(s)) {
      visit(m->getBase(), path, "dereference");
      return;
    }
    if (auto *a = dyn_cast<ArraySubscriptExpr>(s)) {
      visit(a->getBase(), path,
            use == "address" ? "element_address" : "dereference");
      visit(a->getIdx(), "expression");
      return;
    }
    if (auto *ret = dyn_cast<ReturnStmt>(s))
      return visit(ret->getRetValue(), "expression", "return");
    if (auto *call = dyn_cast<CallExpr>(s)) {
      visit(call->getCallee(), "expression");
      for (auto *arg : call->arguments())
        visit(arg, "expression", "argument");
      return;
    }
    if (isa<UnaryExprOrTypeTraitExpr, CXXNoexceptExpr>(s))
      return;
    for (auto *child : s->children())
      visit(child, isa<LambdaExpr>(s) ? "lambda" : "conditional");
  }
};

void inspect(const CXXRecordDecl *decl, const std::string &source,
             ManualFacts &facts) {
  Fields fields;
  for (auto *f : decl->fields())
    if (f->getType()->isPointerType()) {
      auto id = identity(f, source);
      if (!id.empty())
        fields[f] = id;
    }
  if (fields.empty())
    return;
  auto id = identity(decl, source);
  if (id.empty())
    return;
  auto &owner = facts[id];
  auto &ctx = decl->getASTContext();
  auto location = [&](const Decl *d) {
    auto &sm = ctx.getSourceManager();
    return sm.getExpansionLoc(d->getLocation()).printToString(sm);
  };
  owner.name = decl->getQualifiedNameAsString();
  if (!owner.fields.empty() && owner.fields.size() != fields.size())
    owner.gaps.insert("inconsistent_class");
  for (auto &[field, key] : fields) {
    auto access = field->getAccess() == AS_private     ? "private"
                  : field->getAccess() == AS_protected ? "protected"
                                                       : "public";
    auto pointee =
        field->getType()->getPointeeType().getCanonicalType().getAsString();
    auto [it, fresh] = owner.fields.try_emplace(
        key, ManualField{field->getQualifiedNameAsString(), location(field),
                         access, pointee,
                         field->getType().isVolatileQualified() ||
                             field->isMutable()});
    if (!fresh &&
        (it->second.access != access || it->second.pointee != pointee))
      owner.gaps.insert("inconsistent_class");
  }
  if (decl->hasInheritedConstructor() || decl->hasInheritedAssignment())
    owner.gaps.insert("inherited_operation");
  if (decl->isUnion())
    owner.gaps.insert("union_storage");
  if (decl->friend_begin() != decl->friend_end())
    owner.gaps.insert("friend_access");
  for (auto *d : decl->decls()) {
    if (isa<FunctionTemplateDecl>(d))
      owner.gaps.insert("method_template");
    if (auto *r = dyn_cast<CXXRecordDecl>(d);
        r && !r->isImplicit() && r->hasDefinition()) {
      for (auto *nested : r->getDefinition()->methods()) {
        if (nested->isImplicit() || nested->isDeleted())
          continue;
        auto *body = nested->getBody();
        if (!body) {
          owner.gaps.insert("unseen_nested_method");
          continue;
        }
        Body accesses{ctx, fields, {}, {}};
        accesses.visit(body, "nested");
        if (!accesses.events.empty()) {
          owner.gaps.insert("nested_access");
          owner.methods[identity(nested, source)] = {
              nested->getQualifiedNameAsString(),
              "nested_method",
              location(nested),
              location(nested->getDefinition()),
              false,
              std::move(accesses.events)};
        }
      }
    }
  }
  std::map<std::string, std::string> special;
  for (auto *m : decl->methods()) {
    auto kind = role(m);
    if (kind.starts_with("copy_") || kind.starts_with("move_")) {
      auto &state = special[kind];
      if (!m->isDeleted())
        state = m->isDefaulted() ? "defaulted" : "custom";
      else if (state.empty())
        state = "deleted";
    }
    if (m->isImplicit())
      continue;
    auto key = identity(m, source);
    if (key.empty()) {
      owner.gaps.insert("unidentified_method");
      continue;
    }
    auto &method = owner.methods[key];
    method.name = m->getQualifiedNameAsString();
    method.role = kind;
    method.declaration = location(m);
    method.deleted = m->isDeleted();
    if (method.deleted)
      continue;
    auto *def = dyn_cast_or_null<CXXMethodDecl>(m->getDefinition());
    if (!def || !def->getBody())
      continue;
    Body body{ctx, fields, {}, {}};
    if (auto *ctor = dyn_cast<CXXConstructorDecl>(def))
      body.initializers(ctor);
    body.visit(def->getBody(), "direct");
    if (body.bypass && (kind == "dtor" || kind == "ctor"))
      for (auto &event : body.events)
        if (event.kind == "release" || event.kind == "write")
          event.path = "possible_bypass";
    if (!method.definition.empty() &&
        (method.definition != location(def) || method.events != body.events))
      owner.gaps.insert("inconsistent_definition");
    method.definition = location(def);
    method.events = std::move(body.events);
  }
  special.try_emplace("copy_ctor", "implicit");
  special.try_emplace("copy_assign", "implicit");
  special.try_emplace("move_ctor",
                      decl->hasMoveConstructor() ? "implicit" : "suppressed");
  special.try_emplace("move_assign",
                      decl->hasMoveAssignment() ? "implicit" : "suppressed");
  if (!owner.special.empty() && owner.special != special)
    owner.gaps.insert("inconsistent_special_members");
  owner.special = std::move(special);
}
} // namespace

void manualFacts(ASTContext &ctx, const std::string &source,
                 graph::ManualFacts &facts) {
  auto visit = [&](auto &self, const DeclContext *dc) -> void {
    for (auto *d : dc->decls()) {
      if (d->isImplicit() ||
          ctx.getSourceManager().isInSystemHeader(d->getLocation()))
        continue;
      if (isa<NamespaceDecl, LinkageSpecDecl>(d))
        self(self, cast<DeclContext>(d));
      if (auto *decl = dyn_cast<CXXRecordDecl>(d);
          decl && decl->isThisDeclarationADefinition() &&
          !decl->isDependentContext() && !decl->isLambda() &&
          !isa<ClassTemplateSpecializationDecl>(decl)) {
        inspect(decl, source, facts);
        self(self, decl);
      }
    }
  };
  visit(visit, ctx.getTranslationUnitDecl());
}
} // namespace lifegraph::core
