#include "lowering.hpp"

namespace lifegraph::core::lowering {

void Lowering::assign(Slot dst, const Expr *expr) {
  const auto k = mode(dst);
  auto *e = strip(expr);
  if (k == Kind::Raw && isa<CXXThisExpr>(e) && !receiver.empty()) {
    emit(e, Borrow{dst, receiver});
    return;
  }
  if (k == Kind::Pool) {
    auto *ctor = dyn_cast<CXXConstructExpr>(e);
    require(ctor && !ctor->getNumArgs() &&
                ctor->getConstructor()->isDefaultConstructor(),
            "expected empty local vector");
    emit(e, Allocate{dst});
    return;
  }
  if (k == Kind::Scalar) {
    scalar(e);
    return;
  }
  if (auto *addr = dyn_cast<UnaryOperator>(e);
      k == Kind::Raw && addr && addr->getOpcode() == UO_AddrOf) {
    emit(e, Borrow{dst, address(addr->getSubExpr())});
    return;
  }
  if (isa<CXXNullPtrLiteralExpr>(e) ||
      (k == Kind::Raw &&
       e->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull))) {
    emit(e, Release{dst});
    return;
  }
  if (auto *ctor = dyn_cast<CXXConstructExpr>(e)) {
    require(owner(k) || k == Kind::Weak, "unmodeled constructor");
    if (owner(k) && ctor->getNumArgs() == 1 &&
        ctor->getConstructor()->getParent()->isInStdNamespace()) {
      if (auto *n = dyn_cast<CXXNewExpr>(strip(ctor->getArg(0)))) {
        auto *parent = dyn_cast<ClassTemplateSpecializationDecl>(
            ctor->getConstructor()->getParent());
        require(
            parent &&
                parent->getTemplateArgs().get(0).getKind() ==
                    TemplateArgument::Type &&
                parent->getTemplateArgs().get(0).getAsType()->isArrayType() ==
                    n->isArray(),
            "incompatible owner allocation form");
        allocateNew(n, dst);
        return;
      }
    }
    if (k == Kind::Shared && ctor->getNumArgs() == 2) {
      auto parent = handle(ctor->getArg(0));
      auto *fn = ctor->getConstructor();
      require(mode(parent) == Kind::Shared && fn->getNumParams() == 2 &&
                  fn->getParent()->isInStdNamespace() &&
                  fn->getParamDecl(0)->getType()->isLValueReferenceType() &&
                  fn->getParamDecl(1)->getType()->isPointerType(),
              "unsupported alias constructor");
      auto *arg = strip(ctor->getArg(1));
      Slot target;
      if (isa<CXXNullPtrLiteralExpr>(arg)) {
        target = temporary(Kind::Raw);
        emit(arg, Release{target});
      } else if (isa<UnaryOperator>(arg)) {
        target = temporary(Kind::Raw);
        assign(target, arg);
      } else
        target = pointer(arg);
      require(mode(target) == Kind::Raw, "expected raw alias target");
      emit(e, Alias{dst, parent, target});
      return;
    }
    if (!ctor->getNumArgs()) {
      emit(e, Release{dst});
      return;
    }
    require(ctor->getNumArgs() == 1 &&
                (ctor->getConstructor()->isCopyOrMoveConstructor() ||
                 k == Kind::Weak ||
                 isa<CXXNullPtrLiteralExpr>(strip(ctor->getArg(0)))),
            "unsupported owner constructor");
    auto *arg = strip(ctor->getArg(0));
    if (ctor->getConstructor()->isMoveConstructor() && isa<DeclRefExpr>(arg)) {
      emit(e, Transfer{dst, handle(arg)});
      return;
    }
    assign(dst, arg);
    return;
  }
  if (auto *m = dyn_cast<MemberExpr>(e)) {
    auto field = fieldKind(m);
    if (k == Kind::Weak && field == Kind::Shared)
      emit(e, Weaken{dst, pointer(m)});
    else {
      require(field == k && k != Kind::Unique, "unsupported field conversion");
      emit(e,
           FieldLoad{dst, base(m), identity(m->getMemberDecl()), fieldKind(m)});
    }
    return;
  }
  if (isa<DeclRefExpr>(e)) {
    auto src = ref(e);
    if (k == Kind::Weak &&
        (mode(src) == Kind::Shared || mode(src) == Kind::Weak)) {
      emit(e, Weaken{dst, src});
      return;
    }
    require(mode(src) == k, "unsupported conversion");
    if (k == Kind::Raw)
      emit(e, Borrow{dst, src});
    else if (k == Kind::Shared)
      emit(e, Acquire{dst, src});
    else
      throw Unsupported{"unmodeled owner copy"};
    return;
  }
  if (auto *n = dyn_cast<CXXNewExpr>(e)) {
    require(k == Kind::Raw, "expected raw allocation");
    allocateNew(n, dst);
    return;
  }
  if (k == Kind::Shared) {
    if (auto op = poolElement(e)) {
      op->value = dst;
      emit(e, *op);
      return;
    }
  }
  if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
    auto *method = m->getMethodDecl();
    if (method && !method->getParent()->isInStdNamespace() &&
        !options.sharedTypes.contains(
            method->getParent()->getQualifiedNameAsString()) &&
        !method->getParent()->getDescribedClassTemplate() &&
        !isa<ClassTemplateSpecializationDecl>(method->getParent())) {
      call(m, dst);
      return;
    }
    if (method && method->getIdentifier() && method->getName() == "lock" &&
        !m->getNumArgs() && k == Kind::Shared) {
      auto src = pointer(m->getImplicitObjectArgument());
      require(mode(src) == Kind::Weak, "expected weak pointer");
      emit(e, Lock{dst, src});
      return;
    }
    require(method && method->getIdentifier() && method->getName() == "get" &&
                !m->getNumArgs() && k == Kind::Raw,
            "unsupported owner access");
    borrow(e, dst, m->getImplicitObjectArgument());
    return;
  }
  if (auto *c = dyn_cast<CallExpr>(e)) {
    auto *fn = c->getDirectCallee();
    if (standard(fn, "move") && c->getNumArgs() == 1) {
      // std::move is a cast. A const shared handle still binds to the
      // copy overload, so the source remains an owner.
      if (c->getType().isConstQualified()) {
        require(k == Kind::Shared || k == Kind::Weak, "const move");
        assign(dst, c->getArg(0));
        return;
      }
      if (auto *m = dyn_cast<MemberExpr>(strip(c->getArg(0)))) {
        require(owner(k) && fieldKind(m) == k, "unsupported field move");
        emit(e, FieldLoad{dst, base(m), identity(m->getMemberDecl()),
                          fieldKind(m), true});
        return;
      }
      auto src = ref(c->getArg(0));
      require(owner(k) && mode(src) == k && src != dst, "unsupported move");
      emit(e, Transfer{dst, src});
      return;
    }
    if ((standard(fn, "make_shared") && k == Kind::Shared) ||
        (standard(fn, "make_unique") && k == Kind::Unique)) {
      require(fn->getTemplateSpecializationArgs() &&
                  fn->getTemplateSpecializationArgs()->size() &&
                  fn->getTemplateSpecializationArgs()->get(0).getKind() ==
                      TemplateArgument::Type,
              "unresolved factory");
      auto object = fn->getTemplateSpecializationArgs()->get(0).getAsType();
      factory(c, object, dst);
      return;
    }
    call(c, dst);
    return;
  }
  throw Unsupported{"unmodeled initializer"};
}

} // namespace lifegraph::core::lowering
