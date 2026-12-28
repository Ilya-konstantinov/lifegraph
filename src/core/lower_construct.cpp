#include "lowering.hpp"

namespace lifegraph::core::lowering {
// An initializer can dereference a borrow without side effects. Preserve
// those reads rather than relying on Expr::HasSideEffects.
void Lowering::allocationInitializer(const Expr *expr) {
  auto *e = strip(expr);
  if (isa<ImplicitValueInitExpr, CXXScalarValueInitExpr>(e))
    return;
  if (auto *list = dyn_cast<InitListExpr>(e)) {
    for (auto *item : list->inits())
      allocationInitializer(item);
    return;
  }
  if (auto *ctor = dyn_cast<CXXConstructExpr>(e)) {
    require(!ctor->getNumArgs() && ctor->getConstructor()->isTrivial(),
            "allocation constructor effects");
    return;
  }
  scalar(e);
}
// Recognize empty construction by effects, including simple base classes.
// Never assume an omitted raw member is null in a user-provided constructor.
void Lowering::factoryObject(QualType object, unsigned args,
                             bool valueInit) const {
  if (object->isArithmeticType() || object->isEnumeralType())
    return;
  auto *r = object->getAsCXXRecordDecl();
  require(r && r->hasDefinition() && !r->isUnion() && !r->isInStdNamespace() &&
              !r->getNumVBases() && r->getNumBases() <= 1 && !args,
          "nontrivial factory effects");
  std::map<const FieldDecl *, const Expr *> initializers;
  for (auto *ctor : r->ctors()) {
    if (!ctor->isDefaultConstructor())
      continue;
    require(!ctor->getNumParams() && !ctor->isDelegatingConstructor() &&
                !ctor->isInheritingConstructor(),
            "unsupported default construction");
    if (!ctor->isUserProvided())
      continue;
    valueInit = false;
    auto *body = dyn_cast_or_null<CompoundStmt>(ctor->getBody());
    require(body && body->body_empty(), "constructor has effects");
    for (auto *init : ctor->inits()) {
      if (!init->isWritten())
        continue;
      if (init->isBaseInitializer()) {
        auto *call = dyn_cast<CXXConstructExpr>(strip(init->getInit()));
        require(call && !call->getNumArgs() &&
                    call->getConstructor()->isDefaultConstructor(),
                "unsupported base initializer");
      } else {
        require(init->isMemberInitializer(),
                "unsupported constructor initializer");
        initializers[init->getMember()] = init->getInit();
      }
    }
  }
  for (const auto &base : r->bases())
    factoryObject(base.getType(), 0, valueInit);
  for (auto *field : r->fields()) {
    auto *initializer = initializers.contains(field)
                            ? initializers.at(field)
                            : field->getInClassInitializer();
    if (libraryValue(field->getType())) {
      libraryInit(field->getType(), initializer);
      continue;
    }
    auto k = kind(field->getType());
    require(k == Kind::Scalar || k == Kind::Raw || k == Kind::Weak ||
                k == Kind::Unique ||
                (k == Kind::Shared &&
                 field->getType()->getAsCXXRecordDecl()->isInStdNamespace()),
            "unsupported aggregate field");
    auto *init = strip(initializer);
    if (!init) {
      require(valueInit || k != Kind::Raw, "uninitialized pointer field");
      continue;
    }
    if (auto *list = dyn_cast<InitListExpr>(init); list && !list->getNumInits())
      continue;
    if (auto *ctor = dyn_cast<CXXConstructExpr>(init);
        ctor && (!ctor->getNumArgs() ||
                 (owner(k) && ctor->getNumArgs() == 1 &&
                  isa<CXXNullPtrLiteralExpr>(strip(ctor->getArg(0))))))
      continue;
    require((k == Kind::Raw && isa<CXXNullPtrLiteralExpr>(init)) ||
                (k == Kind::Scalar &&
                 isa<IntegerLiteral, FloatingLiteral, CharacterLiteral,
                     CXXBoolLiteralExpr>(init)),
            "unsupported field initializer");
  }
}

} // namespace lifegraph::core::lowering
