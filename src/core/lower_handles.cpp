#include "lowering.hpp"

namespace lifegraph::core::lowering {

Slot Lowering::pointer(const Expr *expr) {
  auto *e = strip(expr);
  if (isa<CXXThisExpr>(e) && !receiver.empty())
    return receiver;
  if (isa<DeclRefExpr>(e))
    return ref(e);
  if (auto *c = dyn_cast<CallExpr>(e)) {
    // std::move is a cast, not a transfer when used as a receiver.
    auto *fn = c->getDirectCallee();
    require(fn && !standard(fn, "move") && !isa<CXXOperatorCallExpr>(e),
            "unsupported pointer call");
  } else
    require(isa<MemberExpr>(e), "unsupported pointer base");
  auto dst = temporary(kind(e->getType()));
  assign(dst, e);
  return dst;
}

void Lowering::borrow(const Expr *site, const Slot &dst, const Expr *object) {
  if (auto *m = dyn_cast<MemberExpr>(strip(object));
      m && (fieldKind(m) == Kind::Unique || fieldKind(m) == Kind::Shared)) {
    // A raw destination observes the unique edge without consuming it.
    emit(site,
         FieldLoad{dst, base(m), identity(m->getMemberDecl()), fieldKind(m)});
    return;
  }
  if (auto op = poolElement(strip(object))) {
    op->value = dst;
    emit(site, *op);
    return;
  }
  require(!isa<MemberExpr>(strip(object)), "unsupported field borrow");
  emit(site, Borrow{dst, handle(object)});
}

Slot Lowering::pointee(const Expr *object) {
  if (!isa<MemberExpr>(strip(object)) && !poolElement(strip(object)))
    return handle(object);
  auto raw = temporary(Kind::Raw);
  borrow(object, raw, object);
  return raw;
}

// Evaluate a glvalue as an address, keeping the lifetime of its object.
Slot Lowering::address(const Expr *expr) {
  auto *e = strip(expr);
  if (auto *u = dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_Deref)
    return pointer(u->getSubExpr());
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
      op && op->getOperator() == OO_Star && op->getNumArgs() == 1) {
    auto raw = temporary(Kind::Raw);
    borrow(e, raw, op->getArg(0));
    return raw;
  }
  if (auto *m = dyn_cast<MemberExpr>(e)) {
    auto *field = dyn_cast<FieldDecl>(m->getMemberDecl());
    require(
        field && !field->getType()->isReferenceType() &&
            (libraryValue(m->getType()) || kind(m->getType()) == Kind::Scalar),
        "unsupported nested member address");
    auto src = base(m);
    emit(e, Access{src});
    auto dst = temporary(Kind::Raw);
    emit(e, Borrow{dst, src, identity(m->getMemberDecl())});
    return dst;
  }
  auto s = ref(e);
  if (mode(s) == Kind::Raw && f.slots.at(s).reference)
    return s;
  require(mode(s) == Kind::Local, "unsupported addressable object");
  auto dst = temporary(Kind::Raw);
  emit(e, Borrow{dst, s});
  return dst;
}

Slot Lowering::base(const MemberExpr *m) {
  require(isa<FieldDecl>(m->getMemberDecl()) &&
              !cast<FieldDecl>(m->getMemberDecl())->getParent()->isUnion(),
          "unsupported field base");
  if (!m->isArrow())
    return address(m->getBase());
  auto *object = strip(m->getBase());
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(object)) {
    require(op->getOperator() == OO_Arrow && op->getNumArgs() == 1,
            "unsupported arrow");
    return pointee(op->getArg(0));
  }
  auto s = pointer(object);
  require(mode(s) == Kind::Raw, "expected raw pointer");
  return s;
}

Kind Lowering::fieldKind(const MemberExpr *m) const {
  auto k = kind(m->getType());
  require(k == Kind::Shared || k == Kind::Weak || k == Kind::Raw ||
              k == Kind::Unique,
          "unsupported pointer field");
  return k;
}

void Lowering::store(const Expr *lhs, const Expr *rhs) {
  auto *e = strip(lhs);
  if (auto op = poolElement(e)) {
    op->action = op->action == PoolAction::Back ? PoolAction::ReplaceBack
                                                : PoolAction::Replace;
    if (rhs && !isa<CXXNullPtrLiteralExpr>(strip(rhs))) {
      op->value = temporary(Kind::Shared);
      assign(op->value, rhs);
      op->move = true;
    }
    emit(e, *op);
    return;
  }
  if (auto *m = dyn_cast<MemberExpr>(e)) {
    auto k = fieldKind(m);
    Slot src;
    bool consume = false;
    if (rhs && !isa<CXXNullPtrLiteralExpr>(strip(rhs))) {
      auto *move = dyn_cast<CallExpr>(strip(rhs));
      if (owner(k) && move && !move->getType().isConstQualified() &&
          standard(move->getDirectCallee(), "move") &&
          move->getNumArgs() == 1 && isa<DeclRefExpr>(strip(move->getArg(0)))) {
        // The move assignment itself consumes the source after evaluating
        // both operands. Do not clear the local before computing the base.
        consume = true;
        src = ref(move->getArg(0));
        require(mode(src) == k, "unsupported field source");
      } else if (isa<DeclRefExpr>(strip(rhs)) && mode(ref(rhs)) == k) {
        require(k != Kind::Unique, "unique field copy");
        src = ref(rhs);
      } else {
        if (owner(k) && move && !move->getType().isConstQualified() &&
            standard(move->getDirectCallee(), "move")) {
          // Moving from a field consumes it. Reject a destination that
          // could depend on that field before operator= executes.
          auto *object = strip(m->getBase());
          if (auto *arrow = dyn_cast<CXXOperatorCallExpr>(object);
              arrow && arrow->getOperator() == OO_Arrow &&
              arrow->getNumArgs() == 1)
            object = strip(arrow->getArg(0));
          require(isa<DeclRefExpr, CXXThisExpr>(object),
                  "order-dependent field move");
        }
        src = temporary(k);
        assign(src, rhs);
      }
    }
    emit(e, FieldStore{base(m), identity(m->getMemberDecl()), src, k, consume});
    return;
  }
  auto dst = ref(e);
  require(owner(mode(dst)) || mode(dst) == Kind::Weak ||
              (rhs && mode(dst) == Kind::Raw),
          "unsupported handle assignment");
  if (rhs)
    assign(dst, rhs);
  else
    emit(e, Release{dst});
}

std::optional<PoolOp> Lowering::poolElement(const Expr *e) {
  const Expr *object = nullptr;
  const Expr *index = nullptr;
  bool back = false;
  if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
    auto *fn = m->getMethodDecl();
    if (!fn || !fn->getIdentifier() || m->getNumArgs() ||
        (fn->getName() != "back" && fn->getName() != "front"))
      return {};
    object = strip(m->getImplicitObjectArgument());
    back = fn->getName() == "back";
  } else if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
             op && op->getOperator() == OO_Subscript && op->getNumArgs() == 2) {
    object = strip(op->getArg(0));
    index = op->getArg(1);
  } else
    return {};
  if (!poolType(object->getType()))
    return {};
  auto pool = ref(object);
  require(mode(pool) == Kind::Pool, "expected local pool");
  PoolOp op{pool, back ? PoolAction::Back : PoolAction::At, {}};
  if (index) {
    auto constant = index->getIntegerConstantExpr(ctx);
    require(constant && !constant->isNegative() &&
                constant->getActiveBits() <= 64 && !index->HasSideEffects(ctx),
            "nonconstant pool index");
    op.index = constant->getZExtValue();
  }
  return op;
}

void Lowering::poolMutation(const CXXMemberCallExpr *m) {
  auto pool = ref(m->getImplicitObjectArgument());
  auto *fn = m->getMethodDecl();
  require(mode(pool) == Kind::Pool && fn && fn->getIdentifier(),
          "unsupported pool mutation");
  auto name = fn->getName();
  if (name == "push_back" && m->getNumArgs() == 1) {
    auto *arg = strip(m->getArg(0));
    if (isa<DeclRefExpr>(arg) &&
        fn->getParamDecl(0)->getType()->isLValueReferenceType()) {
      auto src = ref(arg);
      require(mode(src) == Kind::Shared, "expected shared lvalue");
      emit(m, PoolOp{pool, PoolAction::Push, src});
    } else {
      auto src = temporary(Kind::Shared);
      assign(src, arg);
      emit(m, PoolOp{pool, PoolAction::Push, src, 0, true});
    }
    return;
  }
  require(!m->getNumArgs() && (name == "pop_back" || name == "clear"),
          "unsupported pool operation");
  emit(m,
       PoolOp{pool, name == "clear" ? PoolAction::Clear : PoolAction::Pop, {}});
}

} // namespace lifegraph::core::lowering
