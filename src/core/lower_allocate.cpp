#include "lowering.hpp"

namespace lifegraph::core::lowering {
namespace {
bool scalarElement(QualType t) {
  return t->isArithmeticType() || t->isEnumeralType();
}
// A chain of implicit destructors can drop all outgoing edges at once
// when no user-defined destructor can observe the intermediate steps.
bool simpleCleanup(const CXXRecordDecl *r) {
  while (r) {
    if (!r->hasDefinition() || r->isUnion() || r->getNumVBases() ||
        r->getNumBases() > 1 || r->isInStdNamespace())
      return false;
    auto *d = r->getDestructor();
    if (d && d->isUserProvided())
      return false;
    r = r->getNumBases() ? r->bases_begin()->getType()->getAsCXXRecordDecl()
                         : nullptr;
  }
  return true;
}
// make_shared and make_unique forward the arguments through independent
// standard library functions. Without a selected CXXConstructExpr, accept
// only one possible non-copy constructor, with exact argument types.
const CXXConstructorDecl *
factoryConstructor(ASTContext &ctx, const CXXRecordDecl *r, const CallExpr *c) {
  const CXXConstructorDecl *selected = nullptr;
  for (auto *ctor : r->ctors()) {
    if (ctor->isCopyOrMoveConstructor())
      continue;
    if (ctor->getMinRequiredArguments() > c->getNumArgs() ||
        (!ctor->isVariadic() && ctor->getNumParams() < c->getNumArgs()))
      continue;
    require(!selected && !ctor->isVariadic() &&
                !ctor->getDescribedFunctionTemplate() &&
                !ctor->isInheritingConstructor() && !ctor->isDeleted() &&
                ctor->getNumParams() == c->getNumArgs(),
            "ambiguous factory constructor");
    for (unsigned i = 0; i < c->getNumArgs(); ++i) {
      auto type = ctor->getParamDecl(i)->getType().getNonReferenceType();
      require(ctx.hasSameUnqualifiedType(c->getArg(i)->getType(), type) &&
                  (!type->getAsCXXRecordDecl() ||
                   type->getAsCXXRecordDecl()->getCanonicalDecl() !=
                       r->getCanonicalDecl()),
              "factory argument conversion");
    }
    selected = ctor;
  }
  for (auto *decl : r->decls())
    if (auto *tpl = dyn_cast<FunctionTemplateDecl>(decl))
      require(!isa<CXXConstructorDecl>(tpl->getTemplatedDecl()),
              "templated factory constructor");
  return selected && selected->isUserProvided() ? selected : nullptr;
}

void checkManagedType(const CXXRecordDecl *record, Kind ownerKind) {
  require(record->hasDefinition() && !record->isUnion() &&
              !record->getNumVBases() && record->getNumBases() <= 1 &&
              !record->isInStdNamespace(),
          "unsupported managed type");
  require(simpleCleanup(record) || (record->getDestructor() &&
                                    record->getDestructor()->isUserProvided()),
          "implicit managed base destruction");
  for (auto *r = record; r;
       r = r->getNumBases() ? r->bases_begin()->getType()->getAsCXXRecordDecl()
                            : nullptr) {
    for (auto *m : r->methods()) {
      if (!m->isOverloadedOperator())
        continue;
      auto op = m->getOverloadedOperator();
      require(op != OO_Delete && (op != OO_New || ownerKind != Kind::Unique),
              "class-specific managed allocation");
    }
  }
}
} // namespace

void Lowering::allocateNew(const CXXNewExpr *expr, const Slot &dst) {
  auto type = expr->getAllocatedType();
  auto *allocation = expr->getOperatorNew();
  require(!expr->getNumPlacementArgs() && !expr->shouldNullCheckAllocation() &&
              allocation && !isa<CXXMethodDecl>(allocation),
          "custom or fallible allocation");
  auto *init = expr->getInitializer();
  if (expr->isArray()) {
    require(scalarElement(type), "non-scalar array allocation");
    if (auto size = expr->getArraySize())
      scalar(*size);
    if (init)
      allocationInitializer(init);
    emit(expr, Allocate{dst, 0, 0, true, true});
    return;
  }
  auto *record = type->getAsCXXRecordDecl();
  if (record) {
    require(record->hasDefinition() && !record->isUnion() &&
                !record->getNumVBases() && record->getNumBases() <= 1 &&
                !record->isInStdNamespace(),
            "unsupported allocated record");
    std::string finalizer;
    if (owner(mode(dst))) {
      checkManagedType(record, mode(dst));
      if (!simpleCleanup(record))
        finalizer = identity(record->getDestructor());
    }
    if (auto *ctor = dyn_cast_or_null<CXXConstructExpr>(strip(init));
        ctor &&
        (!type.isTrivialType(ctx) || !ctor->getConstructor()->isTrivial() ||
         ctor->getConstructor()->isUserProvided())) {
      // The old left hand side still owns its object during construction.
      auto tmp = temporary(mode(dst));
      emit(expr, Allocate{tmp, 0, 0, false, true, true, memberOrder(type),
                          finalizer});
      construct(ctor, tmp);
      if (mode(dst) == Kind::Raw)
        emit(expr, Borrow{dst, tmp});
      else
        emit(expr, Transfer{dst, tmp});
      return;
    }
  }
  require(type.isTrivialType(ctx), "nontrivial allocation");
  if (init)
    allocationInitializer(init);
  auto layout = ctx.getTypeInfoInChars(type);
  bool zero = false;
  if (auto *ctor = dyn_cast_or_null<CXXConstructExpr>(strip(init)))
    zero = ctor->requiresZeroInitialization();
  if (auto *list = dyn_cast_or_null<InitListExpr>(strip(init)))
    zero = list->isSemanticForm() && list->getSyntacticForm() &&
           !list->getSyntacticForm()->getNumInits();
  if (record && owner(mode(dst)))
    factoryObject(type, 0, zero);
  emit(expr,
       Allocate{dst, static_cast<std::uint64_t>(layout.Width.getQuantity()),
                static_cast<std::uint64_t>(layout.Align.getQuantity()), false,
                true, zero});
}

void Lowering::deletePointer(const CXXDeleteExpr *expr) {
  auto type = expr->getDestroyedType();
  auto *deallocation = expr->getOperatorDelete();
  require(!type.isNull() && !type->isVoidType() && !type->isIncompleteType() &&
              deallocation && !isa<CXXMethodDecl>(deallocation),
          "unsupported deallocation");
  auto *arg = expr->getArgument();
  if (strip(arg)->isNullPointerConstant(ctx, Expr::NPC_ValueDependentIsNotNull))
    return;
  auto slot = pointer(arg);
  if (expr->isArrayForm())
    require(scalarElement(type), "non-scalar array deallocation");
  else if (auto *record = type->getAsCXXRecordDecl();
           record && !simpleCleanup(record)) {
    auto *d = record->getDestructor();
    require(d && d->isUserProvided() &&
                (!d->isVirtual() || record->hasAttr<FinalAttr>()),
            "unsupported manual destructor");
    emit(expr, Call{{}, identity(d), {slot}, true});
  }
  emit(expr, Destroy{slot, expr->isArrayForm()});
}

void Lowering::factory(const CallExpr *c, QualType type, const Slot &dst) {
  if (type->isArrayType()) {
    require(scalarElement(ctx.getBaseElementType(type)) &&
                !ctx.getAsArrayType(type)->getElementType()->isArrayType(),
            "non-scalar array factory");
    for (auto *arg : c->arguments())
      scalar(arg);
    emit(c, Allocate{dst, 0, 0, true});
    return;
  }
  std::string finalizer;
  if (auto *record = type->getAsCXXRecordDecl()) {
    checkManagedType(record, mode(dst));
    if (!simpleCleanup(record))
      finalizer = identity(record->getDestructor());
    if (auto *ctor = factoryConstructor(ctx, record, c)) {
      auto object = temporary(mode(dst));
      auto address = temporary(Kind::Raw);
      emit(c, Allocate{object, 0, 0, false, false, true, memberOrder(type),
                       finalizer});
      emit(c, Borrow{address, object});
      Call op{{}, identity(ctor), {address}};
      llvm::SmallVector<const Expr *, 8> expressions(c->arg_begin(),
                                                     c->arg_end());
      parameters(ctor, expressions, op);
      emit(c, std::move(op));
      emit(c, Transfer{dst, object});
      return;
    }
  }
  factoryObject(type, c->getNumArgs());
  for (auto *arg : c->arguments())
    scalar(arg);
  emit(c,
       Allocate{dst, 0, 0, false, false, true, memberOrder(type), finalizer});
}
} // namespace lifegraph::core::lowering
