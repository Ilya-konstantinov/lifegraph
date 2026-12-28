#include "count_cfg.hpp"

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>

namespace lifegraph::core {
namespace {
using namespace clang;
using Json = nlohmann::json;

struct Gap {
  std::string reason;
};
void require(bool condition, std::string reason) {
  if (!condition)
    throw Gap{std::move(reason)};
}

std::string location(const SourceManager &sm, SourceLocation loc,
                     const std::string &source) {
  loc = sm.getExpansionLoc(loc);
  if (!loc.isValid())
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

bool listed(const Json &obj, const std::string &key, const std::string &name) {
  if (!obj.contains(key))
    return false;
  for (auto &x : obj.at(key))
    if (x == name)
      return true;
  return false;
}

struct Operation {
  std::string resource, kind;
};
Operation operation(const FunctionDecl *fn, const Json &contracts) {
  auto *method = dyn_cast_or_null<CXXMethodDecl>(fn);
  if (!method || method->isStatic() || !method->getIdentifier())
    return {};
  auto resource = method->getParent()->getQualifiedNameAsString();
  auto &models = contracts.at("resources");
  if (!models.contains(resource))
    return {};
  auto &m = models.at(resource);
  auto name = method->getNameAsString();
  for (auto kind : {"acquire", "release"})
    if (m.at(kind) == name)
      return {resource, kind};
  if (listed(m, "use", name))
    return {resource, "use"};
  return {};
}

// Inventory resolved call expressions independently of eligibility for a
// rewrite. In particular callbacks and functions with unsupported CFGs count.
struct Inventory {
  const Json &contracts;
  const SourceManager &sm;
  const std::string &source, &id, &name;
  CountFacts &out;
  std::set<std::string> acquired;
  std::string barriers;

  void walk(const Stmt *s) {
    if (!s || isa<UnaryExprOrTypeTraitExpr, CXXNoexceptExpr>(s))
      return;
    if (auto *call = dyn_cast<CallExpr>(s)) {
      auto *fn = call->getDirectCallee();
      // Report contract conflicts even if the outer signature or scope is
      // unsupported. These are syntactic sites, not reachability claims.
      if (fn &&
          (contracts.contains("unlock") || contracts.contains("callbacks"))) {
        auto qualified = fn->getQualifiedNameAsString();
        auto note = [&](const std::string &effect) {
          if (!barriers.empty())
            barriers += ", ";
          barriers += effect + " site " + qualified + " at " +
                      location(sm, call->getBeginLoc(), source);
        };
        if (listed(contracts, "unlock", qualified))
          note("unlock");
        if (listed(contracts, "callbacks", qualified))
          note("callback registration");
      }
      auto op = operation(fn, contracts);
      if (op.kind == "acquire" || op.kind == "release") {
        out.sites.insert({id, name, op.resource, op.kind,
                          location(sm, call->getBeginLoc(), source),
                          fn->getQualifiedNameAsString()});
        if (op.kind == "acquire")
          acquired.insert(op.resource);
      }
    }
    for (auto *child : s->children())
      walk(child);
  }
};

bool pointerTo(QualType t, const std::string &resource) {
  if (!t->isPointerType() || t.isVolatileQualified())
    return false;
  auto pointee = t->getPointeeType();
  auto *r = pointee->getAsCXXRecordDecl();
  return r && !isa<ClassTemplateSpecializationDecl>(r) &&
         !pointee.isVolatileQualified() &&
         r->getQualifiedNameAsString() == resource;
}

const VarDecl *local(const Expr *e) {
  auto *ref = e ? dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts()) : nullptr;
  return ref ? dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
}

bool fieldOfThis(const Expr *e, const Json &field) {
  auto *member = e ? dyn_cast<MemberExpr>(e->IgnoreParenImpCasts()) : nullptr;
  return member && isa<FieldDecl>(member->getMemberDecl()) &&
         !member->getType().isVolatileQualified() &&
         field == member->getMemberDecl()->getQualifiedNameAsString() &&
         isa<CXXThisExpr>(member->getBase()->IgnoreParenImpCasts());
}

const VarDecl *declaration(const Stmt *s) {
  auto *d = dyn_cast<DeclStmt>(s);
  if (!d || !d->isSingleDecl())
    return nullptr;
  auto *v = dyn_cast<VarDecl>(d->getSingleDecl());
  return v && v->hasLocalStorage() && v->hasInit() && !v->hasAttr<CleanupAttr>()
             ? v
             : nullptr;
}

// Allowed prefix declarations cannot observe the owner, manipulate the guard
// or invoke a helper. A scalar destination alone says nothing about
// the effects of its initializer. Track which local values are ready to read.
struct ScalarPrefix {
  std::set<const VarDecl *> initialized;

  static bool scalar(QualType t) {
    return !t.isVolatileQualified() &&
           (t->isArithmeticType() || t->isEnumeralType());
  }

  bool pure(const Expr *e) const {
    if (!e || !scalar(e->getType()))
      return false;
    if (auto *ref = dyn_cast<DeclRefExpr>(e)) {
      auto *d = ref->getDecl();
      return isa<EnumConstantDecl, ParmVarDecl>(d) ||
             initialized.contains(dyn_cast<VarDecl>(d));
    }
    if (auto *op = dyn_cast<BinaryOperator>(e)) {
      if (op->isAssignmentOp())
        return false;
    } else if (auto *u = dyn_cast<UnaryOperator>(e)) {
      if (u->getOpcode() != UO_Plus && u->getOpcode() != UO_Minus &&
          u->getOpcode() != UO_Not && u->getOpcode() != UO_LNot)
        return false;
    } else if (!isa<IntegerLiteral, FloatingLiteral, CharacterLiteral,
                    CXXBoolLiteralExpr, ParenExpr, ImplicitCastExpr,
                    CXXStaticCastExpr, CXXFunctionalCastExpr,
                    ConditionalOperator, InitListExpr, ImplicitValueInitExpr,
                    CXXScalarValueInitExpr>(e))
      return false;
    for (auto *child : e->children())
      if (!pure(dyn_cast_or_null<Expr>(child)))
        return false;
    return true;
  }

  bool consume(const Stmt *s) {
    if (isa<NullStmt>(s))
      return true;
    auto *decl = dyn_cast<DeclStmt>(s);
    if (!decl)
      return false;
    for (auto *d : decl->decls()) {
      auto *v = dyn_cast<VarDecl>(d);
      if (!v || !scalar(v->getType()) || !v->hasLocalStorage() ||
          v->hasAttr<CleanupAttr>())
        return false;
      if (v->hasInit()) {
        if (!pure(v->getInit()))
          return false;
        initialized.insert(v);
      }
    }
    return true;
  }
};

// Verify the AST first. Each recognized operation must then have exactly one
// position in the Clang CFG. No unsupported expression is silently skipped.
struct Projection {
  const FunctionDecl *fn;
  const std::string &source;
  const Json &contracts;
  const Json *rule;
  CountModel &model;
  std::set<const VarDecl *> aliases;
  const VarDecl *guard = nullptr;
  std::map<const Stmt *, CountEvent> events;

  std::string where(const Stmt *s) const {
    return location(fn->getASTContext().getSourceManager(), s->getBeginLoc(),
                    source);
  }

  void isolated() {
    require(!isa<CXXMethodDecl>(fn), "isolated entry must be a free function");
    for (auto *v : fn->parameters()) {
      if (pointerTo(v->getType(), model.resource))
        aliases.insert(v);
      else
        require(v->getType()->isBooleanType() &&
                    !v->getType().isVolatileQualified(),
                "unsupported isolated parameter");
    }
    require(aliases.size() == 1 && fn->getNumParams() <= 7,
            "expected one resource pointer and up to six flags");
  }

  void normalCall(const FunctionDecl *callee) const {
    auto name = callee->getQualifiedNameAsString();
    require(!callee->isNoReturn() && !callee->isVariadic() &&
                !listed(contracts, "unlock", name) &&
                !listed(contracts, "callbacks", name),
            "nonreturning, variadic or conflicting effect: " + name);
  }

  CompoundStmt::const_body_iterator protectedOwner(const CompoundStmt *body) {
    ScalarPrefix prefix;
    auto it = body->body_begin();
    auto next = [&]() {
      while (it != body->body_end() && prefix.consume(*it))
        ++it;
      require(it != body->body_end(), "missing guard or getter");
      auto *s = *it++;
      auto *v = declaration(s);
      require(v, "unexpected statement in protected prefix at " + where(s));
      require(!v->getType()->isArithmeticType() &&
                  !v->getType()->isEnumeralType(),
              "unsupported scalar declaration or initializer at " + where(s));
      return v;
    };
    guard = next();
    auto *ctor =
        dyn_cast<CXXConstructExpr>(guard->getInit()->IgnoreParenImpCasts());
    require(ctor &&
                ctor->getConstructor()->getQualifiedNameAsString() ==
                    rule->at("guard").get<std::string>() &&
                ctor->getNumArgs() == 1 && !guard->getType()->isReferenceType(),
            "expected lexical guard after plain scalar declarations");
    normalCall(ctor->getConstructor());
    auto *addr =
        dyn_cast<UnaryOperator>(ctor->getArg(0)->IgnoreParenImpCasts());
    require(addr && addr->getOpcode() == UO_AddrOf &&
                fieldOfThis(addr->getSubExpr(), rule->at("mutex")),
            "guard does not lock the contracted mutex on this");
    auto *v = next();
    auto *call =
        dyn_cast<CXXMemberCallExpr>(v->getInit()->IgnoreParenImpCasts());
    auto *getter = call ? call->getMethodDecl() : nullptr;
    require(getter && !getter->isVirtual() &&
                getter->getQualifiedNameAsString() ==
                    rule->at("getter").get<std::string>() &&
                !call->getNumArgs() &&
                fieldOfThis(call->getImplicitObjectArgument(),
                            rule->at("container")) &&
                pointerTo(v->getType(), model.resource) &&
                pointerTo(getter->getReturnType(), model.resource),
            "expected direct protected getter on the contracted container");
    normalCall(getter);
    aliases.insert(v);
    for (auto *p : fn->parameters()) {
      auto t = p->getType();
      require(t->isScalarType() && !t.isVolatileQualified() &&
                  !pointerTo(t, model.resource),
              "ambiguous resource or unsupported protected parameter");
    }
    return it;
  }

  void preserves(const FunctionDecl *callee) const {
    normalCall(callee);
    auto name = callee->getQualifiedNameAsString();
    require(rule && listed(*rule, "preserves", name) &&
                name != rule->at("getter").get<std::string>() &&
                name != rule->at("guard").get<std::string>(),
            "missing preserves or conflicting effect: " + name);
  }

  void arguments(const Expr *site, const FunctionDecl *callee,
                 llvm::ArrayRef<const Expr *> args) {
    require(!callee->isVariadic() && args.size() == callee->getNumParams(),
            "unsupported argument binding");
    bool use = false;
    for (unsigned i = 0; i < args.size(); ++i) {
      auto t = callee->getParamDecl(i)->getType();
      if (aliases.contains(local(args[i]))) {
        require(pointerTo(t, model.resource),
                "resource escapes through argument");
        use = true;
      } else {
        require(!pointerTo(t, model.resource),
                "argument refers to a different resource");
        check(args[i]);
      }
    }
    if (use)
      events.emplace(site, CountEvent{"use", where(site)});
  }

  void call(const CallExpr *c, bool statement) {
    auto *target = c->getDirectCallee();
    require(target, "indirect call");
    auto *method = dyn_cast<CXXMethodDecl>(target);
    auto *member = dyn_cast<CXXMemberCallExpr>(c);
    require(!method || (member && !method->isVirtual() && !method->isStatic()),
            "unsupported dispatch");
    auto op = operation(target, contracts);
    if (!op.kind.empty()) {
      normalCall(target);
      require(op.resource == model.resource && member &&
                  aliases.contains(local(member->getImplicitObjectArgument())),
              "operation on a different resource or ambiguous receiver");
      require(!c->getNumArgs() && !target->getNumParams(),
              "resource operation with arguments");
      if (op.kind != "use")
        require(statement && target->getReturnType()->isVoidType() &&
                    !c->getBeginLoc().isMacroID() &&
                    !c->getEndLoc().isMacroID(),
                "count change must be a standalone void call outside macros");
      else
        require(!target->getReturnType()->isPointerType() &&
                    !target->getReturnType()->isReferenceType(),
                "use may expose an alias");
      events.emplace(c, CountEvent{op.kind, where(c)});
      return;
    }
    require(member || isa<DeclRefExpr>(c->getCallee()->IgnoreParenImpCasts()),
            "indirect preserving callee");
    preserves(target);
    if (member)
      require(fieldOfThis(member->getImplicitObjectArgument(),
                          rule->at("container")),
              "preserving call on unexpected receiver");
    arguments(c, target, {c->getArgs(), c->getNumArgs()});
  }

  void mutation(const Expr *e) {
    e = e->IgnoreParenImpCasts();
    require(e->getType()->isArithmeticType() &&
                !e->getType().isVolatileQualified(),
            "non-scalar mutation");
    auto *v = local(e);
    if (v && v->hasLocalStorage() && !v->getType()->isReferenceType())
      return;
    auto *index = dyn_cast<ArraySubscriptExpr>(e);
    require(rule && index &&
                isa_and_nonnull<ParmVarDecl>(local(index->getBase())),
            "mutation outside local scalar or output array");
  }

  void check(const Stmt *s, bool statement = false) {
    if (!s)
      return;
    if (auto *body = dyn_cast<CompoundStmt>(s)) {
      for (auto *child : body->body())
        check(child, true);
      return;
    }
    if (auto *decl = dyn_cast<DeclStmt>(s)) {
      auto *v = declaration(decl);
      require(v && !v->getType().isVolatileQualified() &&
                  !v->getType()->isReferenceType(),
              "unsupported declaration");
      if (pointerTo(v->getType(), model.resource)) {
        require(aliases.contains(local(v->getInit())),
                "untracked resource initializer");
        aliases.insert(v);
      } else {
        require(!v->getType()->isPointerType(), "unsupported pointer alias");
        check(v->getInit());
      }
      return;
    }
    if (auto *c = dyn_cast<CallExpr>(s))
      return call(c, statement);
    if (auto *c = dyn_cast<CXXConstructExpr>(s)) {
      preserves(c->getConstructor());
      return arguments(c, c->getConstructor(), {c->getArgs(), c->getNumArgs()});
    }
    if (auto *ref = dyn_cast<DeclRefExpr>(s)) {
      auto *v = dyn_cast<VarDecl>(ref->getDecl());
      require(!ref->getType().isVolatileQualified() &&
                  (!v ||
                   (!aliases.contains(v) && v != guard &&
                    (v->hasLocalStorage() || v->getType().isConstQualified()))),
              "resource or guard escape, volatile or global access");
      return;
    }
    if (auto *branch = dyn_cast<IfStmt>(s)) {
      require(!branch->getInit() && !branch->getConditionVariable(),
              "unsupported branch declaration");
      check(branch->getCond());
      check(branch->getThen(), true);
      check(branch->getElse(), true);
      return;
    }
    if (auto *loop = dyn_cast<ForStmt>(s)) {
      require(!loop->getConditionVariable(), "unsupported loop declaration");
      check(loop->getInit());
      check(loop->getCond());
      check(loop->getInc());
      check(loop->getBody(), true);
      return;
    }
    if (auto *loop = dyn_cast<WhileStmt>(s)) {
      require(!loop->getConditionVariable(), "unsupported loop declaration");
      check(loop->getCond());
      check(loop->getBody(), true);
      return;
    }
    if (auto *op = dyn_cast<BinaryOperator>(s)) {
      if (op->isAssignmentOp())
        mutation(op->getLHS());
    } else if (auto *u = dyn_cast<UnaryOperator>(s)) {
      if (u->isIncrementDecrementOp())
        mutation(u->getSubExpr());
      require(u->getOpcode() != UO_AddrOf && u->getOpcode() != UO_Deref,
              "address or indirect access");
    } else if (auto *ret = dyn_cast<ReturnStmt>(s)) {
      require(!ret->getRetValue(), "unsupported return value");
    } else if (auto *m = dyn_cast<MemberExpr>(s)) {
      require(isa<FieldDecl>(m->getMemberDecl()) &&
                  !m->getType().isVolatileQualified() &&
                  !m->getType()->isPointerType(),
              "unsupported field access");
    } else if (!isa<ImplicitCastExpr, ParenExpr, ConditionalOperator,
                    ArraySubscriptExpr, CXXBoolLiteralExpr, IntegerLiteral,
                    FloatingLiteral, CharacterLiteral, BreakStmt, ContinueStmt,
                    NullStmt>(s)) {
      throw Gap{"unsupported " + std::string(s->getStmtClassName()) + " at " +
                where(s)};
    }
    for (auto *child : s->children())
      check(child);
  }

  void project() {
    auto *body = dyn_cast<CompoundStmt>(fn->getBody());
    require(body && fn->getReturnType()->isVoidType() && !fn->isVariadic() &&
                !isa<CXXConstructorDecl, CXXDestructorDecl>(fn),
            "expected ordinary void function");
    if (rule) {
      for (auto it = protectedOwner(body); it != body->body_end(); ++it)
        check(*it, true);
    } else {
      isolated();
      check(body);
    }

    auto &ctx = fn->getASTContext();
    CFG::BuildOptions opts;
    opts.AddImplicitDtors = true;
    opts.AddTemporaryDtors = true;
    opts.setAllAlwaysAdd();
    auto cfg = CFG::buildCFG(fn, fn->getBody(), &ctx, opts);
    require(bool(cfg), "CFG construction failed");
    model.entry = cfg->getEntry().getBlockID();
    std::set<const Stmt *> emitted;
    bool cleanup = false;
    for (auto *block : *cfg) {
      auto &b = model.blocks[block->getBlockID()];
      for (auto element : *block) {
        if (auto item = element.getAs<CFGStmt>()) {
          auto *stmt = item->getStmt();
          if (auto it = events.find(stmt); it != events.end()) {
            require(emitted.insert(stmt).second, "ambiguous CFG operation");
            b.events.push_back(it->second);
          }
        } else if (auto dtor = element.getAs<CFGAutomaticObjDtor>()) {
          auto *d = dtor->getDestructorDecl(ctx);
          require(d && !d->isNoReturn(), "unresolved destructor");
          if (guard && dtor->getVarDecl() == guard)
            cleanup = true;
          else
            preserves(d);
        } else
          throw Gap{"unsupported CFG cleanup or effect"};
      }
      for (auto next : block->succs())
        if (auto *dest = next.getReachableBlock())
          b.successors.push_back(dest->getBlockID());
    }
    require(!guard || cleanup, "guard scope has no automatic cleanup");
    require(emitted.size() == events.size(),
            "incomplete CFG operation mapping");
  }
};
} // namespace

void countFacts(const FunctionDecl *fn, const std::string &id,
                const std::string &source, const Json &contracts,
                CountFacts &out) {
  if (!contracts.contains("resources"))
    return;
  auto &sm = fn->getASTContext().getSourceManager();
  auto name = fn->getQualifiedNameAsString();
  Inventory inventory{contracts, sm, source, id, name, out, {}, {}};
  if (auto *ctor = dyn_cast<CXXConstructorDecl>(fn))
    for (auto *init : ctor->inits())
      inventory.walk(init->getInit());
  inventory.walk(fn->getBody());
  const Json *entry = nullptr, *rule = nullptr;
  bool ambiguous = false;
  if (contracts.contains("entries") && contracts.at("entries").contains(name))
    entry = &contracts.at("entries").at(name);
  if (auto *method = dyn_cast<CXXMethodDecl>(fn);
      method && contracts.contains("protected")) {
    auto parent = method->getParent()->getQualifiedNameAsString();
    for (auto &candidate : contracts.at("protected")) {
      auto field = candidate.at("mutex").get<std::string>();
      if (field.substr(0, field.rfind("::")) == parent &&
          inventory.acquired.contains(
              candidate.at("resource").get<std::string>())) {
        if (entry || rule)
          ambiguous = true;
        rule = &candidate;
      }
    }
  }
  if (!entry && !rule)
    return;
  CountModel model;
  model.id = id;
  model.name = name;
  model.location = location(sm, fn->getLocation(), source);
  model.resource = (rule ? *rule : *entry).at("resource").get<std::string>();
  model.mode = rule ? "protected" : "isolated";
  model.holds = rule ? 1 : entry->at("holds").get<unsigned>();
  try {
    require(!ambiguous, "ambiguous contracts");
    require(inventory.barriers.empty(), inventory.barriers);
    require(rule ? rule->at("effects") ==
                       "exclusive_guard_stable_owner_count_only"
                 : entry->at("effects") == "isolated_count_only",
            "unsupported count assumptions");
    Projection{fn, source, contracts, rule, model, {}, nullptr, {}}.project();
  } catch (const Gap &gap) {
    model.blocks.clear();
    model.reason = gap.reason;
  }
  out.models.push_back(std::move(model));
}
} // namespace lifegraph::core
