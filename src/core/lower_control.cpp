#include "lowering.hpp"
#include "type_observations.hpp"

namespace lifegraph::core::lowering {

namespace {
// A scalar truth value may be reused only when every occurrence reads the
// parameter by value. Assignments, address-taking and reference binding all
// prevent this refinement, even when they occur in an unreachable arm.
std::set<const ParmVarDecl *> invariantBooleans(const FunctionDecl *fn) {
  std::set<const ParmVarDecl *> candidates;
  for (auto *p : fn->parameters())
    if (p->getType()->isBooleanType() && !p->getType().isVolatileQualified())
      candidates.insert(p);
  auto visit = [&](auto &self, const Stmt *s, bool read) -> void {
    if (!s || candidates.empty())
      return;
    if (auto *ref = dyn_cast<DeclRefExpr>(s)) {
      if (!read)
        candidates.erase(dyn_cast<ParmVarDecl>(ref->getDecl()));
      return;
    }
    if (auto *l = dyn_cast<LambdaExpr>(s))
      for (const auto &capture : l->captures())
        if (capture.capturesVariable())
          candidates.erase(dyn_cast<ParmVarDecl>(capture.getCapturedVar()));
    auto *cast = dyn_cast<ImplicitCastExpr>(s);
    bool next = (cast && cast->getCastKind() == CK_LValueToRValue) ||
                (isa<ParenExpr>(s) && read);
    for (auto *child : s->children())
      self(self, child, next);
  };
  visit(visit, fn->getBody(), false);
  if (auto *ctor = dyn_cast<CXXConstructorDecl>(fn))
    for (auto *init : ctor->inits())
      visit(visit, init->getInit(), false);
  return candidates;
}
} // namespace

void Lowering::statement(const Stmt *s) {
  if (auto *d = dyn_cast<DeclStmt>(s)) {
    require(d->isSingleDecl(), "compound declaration");
    auto *v = dyn_cast<VarDecl>(d->getSingleDecl());
    auto dst = slot(v);
    if (libraryGuard(v->getType()))
      initializeGuard(v, dst);
    else if (libraryView(v->getType()))
      emit(s, Borrow{dst, viewSource(v->getInit())});
    else if (mode(dst) == Kind::Local)
      localObject(v, dst);
    else if (v->getType()->isLValueReferenceType()) {
      require(mode(dst) == Kind::Raw && v->hasInit(), "local owner reference");
      auto src = address(v->getInit());
      emit(s, Access{src});
      emit(s, Borrow{dst, src});
    } else if (v->hasInit())
      assign(dst, v->getInit());
    else if (mode(dst) == Kind::Raw)
      emit(s, Release{dst, false, true});
    else
      require(mode(dst) == Kind::Scalar, "uninitialized pointer");
    return;
  }
  if (auto *r = dyn_cast<ReturnStmt>(s)) {
    Slot value;
    if (auto *arg = r->getRetValue()) {
      if (f.result == Kind::Void)
        statement(arg);
      else if (f.result == Kind::Scalar)
        scalar(arg);
      else if (isa<DeclRefExpr>(strip(arg)))
        value = ref(arg);
      else {
        value = fresh("<return>", f.result);
        assign(value, arg);
      }
    }
    emit(s, Return{value});
    return;
  }
  auto *e = dyn_cast<Expr>(s);
  require(e, "unsupported statement");
  e = strip(e);
  if (auto *del = dyn_cast<CXXDeleteExpr>(e)) {
    deletePointer(del);
    return;
  }
  if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
    auto *method = m->getMethodDecl();
    if (method && !method->getParent()->isInStdNamespace() &&
        !isa<ClassTemplateSpecializationDecl>(method->getParent())) {
      if (m->getType()->isArithmeticType() || m->getType()->isEnumeralType())
        scalar(m);
      else
        call(m, {});
      return;
    }
    if (libraryCall(m))
      return;
    if (poolType(strip(m->getImplicitObjectArgument())->getType())) {
      poolMutation(m);
      return;
    }
    require(
        method && method->getIdentifier() && method->getName() == "reset" &&
            (!m->getNumArgs() ||
             (m->getNumArgs() == 1 && isa<CXXDefaultArgExpr>(m->getArg(0)) &&
              kind(strip(m->getImplicitObjectArgument())->getType()) ==
                  Kind::Unique)),
        "unknown method effects");
    store(m->getImplicitObjectArgument(), nullptr);
    return;
  }
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(e)) {
    if (viewIndex(op))
      return;
    require(op->getOperator() == OO_Equal && op->getNumArgs() == 2,
            "unmodeled operator");
    require(!libraryView(op->getArg(0)->getType()), "string view assignment");
    store(op->getArg(0), op->getArg(1));
    return;
  }
  if (auto *c = dyn_cast<CallExpr>(e)) {
    if (c->getType()->isArithmeticType() || c->getType()->isEnumeralType())
      scalar(c);
    else
      call(c, {});
    return;
  }
  if (auto *b = dyn_cast<BinaryOperator>(e);
      b && b->getOpcode() == BO_Assign &&
      b->getLHS()->getType()->isPointerType()) {
    store(b->getLHS(), b->getRHS());
    return;
  }
  scalar(e);
}

void Lowering::lifetime(const CFGElement &element, const Stmt *&site) {
  if (auto init = element.getAs<CFGInitializer>()) {
    site = init->getInitializer()->getInit();
    initializeMember(init->getInitializer());
    cleanup(site);
  } else if (auto d = element.getAs<CFGAutomaticObjDtor>()) {
    site = d->getTriggerStmt();
    destruction(d->getVarDecl(), site);
  } else if (auto life = element.getAs<CFGLifetimeEnds>()) {
    auto *v = life->getVarDecl();
    if (!v->needsDestruction(ctx)) {
      auto s = slot(v);
      if (owner(mode(s)) || mode(s) == Kind::Local)
        emit(life->getTriggerStmt(), Release{s, true});
    }
  } else if (auto base = element.getAs<CFGBaseDtor>()) {
    baseDestruction(*base, site);
  } else if (auto member = element.getAs<CFGMemberDtor>()) {
    if (libraryValue(member->getFieldDecl()->getType()))
      return;
    auto k = kind(member->getFieldDecl()->getType());
    require(owner(k) || k == Kind::Weak, "nontrivial member destructor");
    require(f.destroying && !receiver.empty(), "missing destructor receiver");
    emit(site,
         FieldStore{
             receiver, identity(member->getFieldDecl()), {}, k, false, true});
  } else if (!element.getAs<CFGDeleteDtor>())
    throw Unsupported{"unsupported CFG cleanup"};
}

Function Lowering::run(const FunctionDecl *fn) {
  f.name = fn->getQualifiedNameAsString();
  f.location = location(fn->getLocation());
  f.id = identity(fn);
  try {
    if (auto *method = dyn_cast<CXXMethodDecl>(fn)) {
      if (!method->isStatic())
        f.record = identity(method->getParent());
      f.constructing = isa<CXXConstructorDecl>(method);
      f.destroying = isa<CXXDestructorDecl>(method);
      if (f.constructing || f.destroying)
        validateSpecial(method);
      // An entry analyzes this definition. At call sites virtual dispatch
      // still needs a statically unique target.
      if (!method->isStatic()) {
        receiver = fresh("<this>", Kind::Raw);
        f.params.push_back(receiver);
      }
    }
    require(!fn->isVariadic(), "variadic function");
    f.result = kind(fn->getReturnType());
    for (auto *v : fn->parameters())
      f.params.push_back(slot(v));
    for (auto *v : invariantBooleans(fn))
      f.slots.at(slot(v)).invariantBool = true;
    // Clang's CFG can mention a destructor before the declaration. Bind
    // local IDs in lexical order so removing one automatic destructor does
    // not renumber other slots. Materialize only the slots actually lowered.
    auto reserve = [&](auto &self, const Stmt *stmt) -> void {
      if (!stmt)
        return;
      if (auto *decl = dyn_cast<DeclStmt>(stmt))
        for (auto *d : decl->decls())
          if (auto *var = dyn_cast<VarDecl>(d);
              var && var->hasLocalStorage() && !reserved.contains(var))
            reserved.emplace(var, "v" + std::to_string(nextSlot++));
      for (auto *child : stmt->children())
        self(self, child);
    };
    reserve(reserve, fn->getBody());
    CFG::BuildOptions opts;
    opts.AddInitializers = true;
    opts.AddImplicitDtors = true;
    opts.AddLifetime = true;
    auto cfg = CFG::buildCFG(fn, fn->getBody(), &ctx, opts);
    require(bool(cfg), "CFG construction failed");
    f.entry = cfg->getEntry().getBlockID();
    for (auto *b : *cfg)
      lowerBlock(*b);
    if (std::ranges::any_of(f.slots, [](const auto &item) {
          return item.second.kind == Kind::Shared;
        }))
      for (auto *v : typeObservations(fn))
        if (auto it = variables.find(v);
            it != variables.end() && mode(it->second) == Kind::Shared)
          f.slots.at(it->second).observesType = true;
  } catch (const Unsupported &e) {
    f.blocks.clear();
    block = &f.blocks[f.entry];
    emit(nullptr, UnknownEffect{e.why, true});
  }
  return std::move(f);
}

} // namespace lifegraph::core::lowering
