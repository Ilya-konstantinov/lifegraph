#include "lowering.hpp"

namespace lifegraph::core::lowering {
namespace {
// A pointer test is useful both as a CFG guard and as an ordinary value.
// In the latter case retain the operand's effects without refining a branch.
struct Test {
  const Expr *operand = nullptr;
  bool smart = false;
  bool inverted = false;
};

bool nullLiteral(const Expr *e) {
  if (auto *n = dyn_cast<IntegerLiteral>(e))
    return n->getValue().isZero();
  return isa<CXXNullPtrLiteralExpr, GNUNullExpr>(e);
}

Test pointerTest(const Expr *e) {
  bool inverted = false;
  for (;;) {
    e = strip(e);
    if (auto *u = dyn_cast<UnaryOperator>(e); u && u->getOpcode() == UO_LNot) {
      inverted = !inverted;
      e = u->getSubExpr();
    } else if (auto *r = dyn_cast<CXXRewrittenBinaryOperator>(e)) {
      // C++20 may rewrite != as a negated == with reversed operands.
      e = r->getSemanticForm();
    } else if (auto *c = dyn_cast<ExplicitCastExpr>(e);
               c && c->getType()->isBooleanType()) {
      e = c->getSubExpr();
    } else
      break;
  }
  if (e->getType()->isPointerType())
    return {e, false, inverted};
  if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
    auto *fn = dyn_cast_or_null<CXXConversionDecl>(m->getMethodDecl());
    if (fn && fn->getConversionType()->isBooleanType() &&
        fn->getParent()->isInStdNamespace())
      return {m->getImplicitObjectArgument(), true, inverted};
  }
  const Expr *left, *right;
  bool smart = false;
  if (auto *b = dyn_cast<BinaryOperator>(e); b && b->isEqualityOp()) {
    left = strip(b->getLHS());
    right = strip(b->getRHS());
    inverted ^= b->getOpcode() == BO_EQ;
  } else if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
             op && op->getNumArgs() == 2 &&
             (op->getOperator() == OO_EqualEqual ||
              op->getOperator() == OO_ExclaimEqual) &&
             op->getDirectCallee() &&
             op->getDirectCallee()->isInStdNamespace()) {
    left = strip(op->getArg(0));
    right = strip(op->getArg(1));
    inverted ^= op->getOperator() == OO_EqualEqual;
    smart = true;
  } else
    return {};
  if (nullLiteral(left))
    std::swap(left, right);
  if (!nullLiteral(right) || (!smart && !left->getType()->isPointerType()))
    return {};
  return {left, smart, inverted};
}
} // namespace

void Lowering::scalar(const Expr *expr) {
  auto *e = strip(expr);
  if (isa<IntegerLiteral, FloatingLiteral, CharacterLiteral, CXXBoolLiteralExpr,
          CXXScalarValueInitExpr, ImplicitValueInitExpr>(e))
    return;
  if (auto *d = dyn_cast<DeclRefExpr>(e)) {
    if (isa<EnumConstantDecl>(d->getDecl()))
      return;
    if (auto *v = dyn_cast<VarDecl>(d->getDecl());
        v && v->isConstexpr() && kind(v->getType()) == Kind::Scalar)
      return;
    auto s = ref(e);
    auto *v = dyn_cast<VarDecl>(d->getDecl());
    if (mode(s) == Kind::Raw && v && v->getType()->isLValueReferenceType() &&
        kind(e->getType()) == Kind::Scalar)
      emit(e, Access{s});
    else
      require(mode(s) == Kind::Scalar, "unmodeled pointer conversion");
    return;
  }
  if (auto *trait = dyn_cast<UnaryExprOrTypeTraitExpr>(e)) {
    require(
        (trait->getKind() == UETT_SizeOf || trait->getKind() == UETT_AlignOf) &&
            !trait->getTypeOfArgument()->isVariablyModifiedType(),
        "evaluated type trait");
    return;
  }
  if (auto *arg = dyn_cast<CXXDefaultArgExpr>(e)) {
    scalar(arg->getExpr());
    return;
  }
  if (auto test = pointerTest(e);
      test.operand && !e->getType()->isPointerType()) {
    if (test.smart)
      pointee(test.operand);
    else
      pointer(test.operand);
    return;
  }
  if (auto *c = dyn_cast<ExplicitCastExpr>(e)) {
    auto *arg = strip(c->getSubExpr());
    if (c->getType()->isVoidType() && arg->getType()->isPointerType()) {
      pointer(arg);
      return;
    }
    require(
        (c->getType()->isVoidType() || kind(c->getType()) == Kind::Scalar) &&
            kind(arg->getType()) == Kind::Scalar,
        "unsupported scalar cast");
    scalar(arg);
    return;
  }
  if (auto *b = dyn_cast<BinaryOperator>(e)) {
    require(!b->isLogicalOp() && !b->isCommaOp() &&
                kind(b->getType()) == Kind::Scalar,
            "compound control or pointer expression");
    const auto start = block->instructions.size();
    scalar(b->getRHS());
    const auto middle = block->instructions.size();
    scalar(b->getLHS());
    // Assignments sequence the RHS first since C++17. For arithmetic and
    // comparisons do not impose an order on a call and a second heap read.
    if (!(b->isAssignmentOp() && ctx.getLangOpts().CPlusPlus17) &&
        start != middle && middle != block->instructions.size()) {
      for (auto i = start; i < block->instructions.size(); ++i)
        if (std::holds_alternative<Call>(block->instructions[i].op)) {
          block->instructions.resize(start);
          throw Unsupported{"order-dependent scalar operands"};
        }
    }
    return;
  }
  if (auto *u = dyn_cast<UnaryOperator>(e)) {
    require(kind(u->getType()) == Kind::Scalar, "non-scalar unary operation");
    if (u->getOpcode() == UO_Deref)
      emit(e, Access{pointer(u->getSubExpr())});
    else
      scalar(u->getSubExpr());
    return;
  }
  if (auto *m = dyn_cast<MemberExpr>(e)) {
    require(kind(m->getType()) == Kind::Scalar, "unmodeled member");
    emit(e, Access{base(m)});
    return;
  }
  if (auto *sub = dyn_cast<ArraySubscriptExpr>(e)) {
    require(kind(e->getType()) == Kind::Scalar &&
                !sub->getIdx()->HasSideEffects(ctx),
            "unsupported array subscript");
    auto *array = strip(sub->getBase());
    Slot storage;
    if (auto *member = dyn_cast<MemberExpr>(array);
        member && member->getType()->isArrayType())
      storage = base(member);
    else {
      require(array->getType()->isPointerType(), "unsupported array base");
      storage = pointer(array);
    }
    scalar(sub->getIdx());
    emit(e, Access{storage});
    return;
  }
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(e)) {
    if (viewIndex(op))
      return;
    if (op->getOperator() == OO_Subscript && op->getNumArgs() == 2 &&
        kind(e->getType()) == Kind::Scalar) {
      auto *fn = dyn_cast_or_null<CXXMethodDecl>(op->getDirectCallee());
      require(fn && fn->getParent()->isInStdNamespace() &&
                  !op->getArg(1)->HasSideEffects(ctx),
              "unsupported array operator");
      auto storage = pointee(op->getArg(0));
      scalar(op->getArg(1));
      emit(e, Access{storage});
      return;
    }
    require(op->getOperator() == OO_Star && op->getNumArgs() == 1 &&
                kind(e->getType()) == Kind::Scalar,
            "unsupported operator");
    emit(e, Access{pointee(op->getArg(0))});
    return;
  }
  if (auto *c = dyn_cast<CallExpr>(e)) {
    require(kind(c->getType()) == Kind::Scalar, "non-scalar call");
    call(c, temporary(Kind::Scalar));
    return;
  }
  throw Unsupported{"unmodeled scalar expression"};
}

bool Lowering::condition(const Expr *cond) {
  if (!cond)
    return false;
  if (auto test = pointerTest(cond); test.operand) {
    block->condition =
        test.smart ? pointee(test.operand) : pointer(test.operand);
    return test.inverted;
  }
  auto *e = strip(cond);
  bool inverted = false;
  while (auto *op = dyn_cast<UnaryOperator>(e)) {
    if (op->getOpcode() != UO_LNot)
      break;
    inverted = !inverted;
    e = strip(op->getSubExpr());
  }
  if (auto *refExpr = dyn_cast<DeclRefExpr>(e);
      refExpr && isa<ParmVarDecl>(refExpr->getDecl())) {
    auto s = ref(e);
    if (f.slots.at(s).invariantBool) {
      block->condition = s;
      return inverted;
    }
  }
  scalar(cond);
  return false;
}
} // namespace lifegraph::core::lowering
