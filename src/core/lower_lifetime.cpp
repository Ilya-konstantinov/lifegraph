#include "lowering.hpp"
#include <llvm/Support/SaveAndRestore.h>

namespace lifegraph::core::lowering {
namespace {
const CXXRecordDecl *directBase(const CXXRecordDecl *r) {
  return r->getNumBases() ? r->bases_begin()->getType()->getAsCXXRecordDecl()
                          : nullptr;
}
// A single nonvirtual chain has just one instance of each declaring class.
// Its fields therefore remain distinct by USR on the original receiver.
bool ordinary(const CXXRecordDecl *r) {
  if (!r)
    return false;
  for (; r; r = directBase(r))
    if (!r->hasDefinition() || r->isUnion() || r->isInStdNamespace() ||
        r->getNumVBases() || r->getNumBases() > 1 ||
        (r->getNumBases() && !directBase(r)))
      return false;
  return true;
}
bool explicitDestructor(const CXXRecordDecl *record) {
  const auto *d = record->getDestructor();
  return d && !d->isDefaulted() && !d->isImplicit();
}
} // namespace

MemberOrder Lowering::memberOrder(QualType type) const {
  MemberOrder order;
  const auto *r = type->getAsCXXRecordDecl();
  if (!r)
    return order;
  require(ordinary(r), "unsupported member release order");
  for (; r; r = directBase(r)) {
    llvm::SmallVector<const FieldDecl *, 8> members(r->field_begin(),
                                                    r->field_end());
    for (auto *field : llvm::reverse(members)) {
      auto t = field->getType();
      if (!t.isDestructedType() || libraryValue(t))
        continue;
      auto k = kind(t);
      require(owner(k) || k == Kind::Weak, "unsupported member destruction");
      order.emplace_back(identity(field), k);
    }
  }
  return order;
}

void Lowering::validateSpecial(const CXXMethodDecl *method) {
  auto *r = method->getParent();
  require(ordinary(r), "unsupported base or union lifetime");
  specialRecord = r;
  if (auto *ctor = dyn_cast<CXXConstructorDecl>(method)) {
    require(!ctor->isDelegatingConstructor() &&
                !ctor->isInheritingConstructor(),
            "delegating or inherited constructor");
    std::set<const FieldDecl *> initialized;
    for (auto *init : ctor->inits())
      if (init->isMemberInitializer())
        initialized.insert(init->getMember());
    for (auto *member : r->fields()) {
      if (member->getType()->isPointerType())
        require(initialized.contains(member), "uninitialized raw member");
      if (member->getType()->isReferenceType())
        throw Unsupported{"reference member lifetime"};
    }
  }
}

void Lowering::initializeMember(const CXXCtorInitializer *init) {
  require(!receiver.empty(), "missing constructor receiver");
  auto *e = strip(init->getInit());
  require(e, "missing member initializer");
  if (init->isBaseInitializer()) {
    auto *ctor = dyn_cast<CXXConstructExpr>(e);
    require(!init->isBaseVirtual() && ctor &&
                ordinary(ctor->getConstructor()->getParent()),
            "unsupported base initializer");
    construct(ctor, receiver);
    return;
  }
  require(init->isMemberInitializer(), "unsupported constructor initializer");
  auto *member = init->getMember();
  auto type = member->getType();
  if (auto *def = dyn_cast<CXXDefaultInitExpr>(e))
    e = strip(def->getExpr());
  if (libraryValue(type)) {
    libraryInit(type, e);
    return;
  }
  if (type->isArrayType()) {
    require(ctx.getBaseElementType(type)->isArithmeticType(),
            "non-scalar array member");
    allocationInitializer(e);
    return;
  }
  auto k = kind(type);
  if (k == Kind::Scalar) {
    allocationInitializer(e);
    return;
  }
  require(owner(k) || k == Kind::Raw || k == Kind::Weak,
          "unsupported member type");
  auto field = identity(member);
  if (auto *list = dyn_cast<InitListExpr>(e)) {
    require(list->getNumInits() <= 1, "member initializer list");
    e = list->getNumInits() ? strip(list->getInit(0)) : nullptr;
  }
  if (!e ||
      isa<ImplicitValueInitExpr, CXXScalarValueInitExpr, CXXNullPtrLiteralExpr>(
          e)) {
    emit(init->getInit(), FieldStore{receiver, field, {}, k});
    return;
  }
  auto value = temporary(k);
  assign(value, e);
  emit(e, FieldStore{receiver, field, value, k, owner(k)});
}

void Lowering::construct(const CXXConstructExpr *ctor, const Slot &object) {
  auto *target = ctor->getConstructor();
  if (target->isImplicit() || target->isDefaulted()) {
    // Implicit constructors have no separately extracted Function. Follow
    // Clang's semantic initializers, including any user-provided base call.
    require(target->isDefaultConstructor() && !ctor->getNumArgs() &&
                !target->isInheritingConstructor(),
            "implicit copy or inherited construction");
    auto *record = target->getParent();
    llvm::SaveAndRestore<Slot> guard(receiver, object);
    bool base = false;
    std::set<const FieldDecl *> initialized;
    for (auto *init : target->inits()) {
      base |= init->isBaseInitializer();
      if (init->isMemberInitializer())
        initialized.insert(init->getMember());
      // Each initializer is a full expression. Keep temporaries belonging
      // to an enclosing call, but destroy this initializer's temporaries.
      const auto prior = temporaries.size();
      initializeMember(init);
      while (temporaries.size() > prior) {
        emit(init->getInit(), Release{temporaries.back()});
        temporaries.pop_back();
      }
    }
    require(base || !record->getNumBases(), "missing base initializer");
    for (auto *field : record->fields()) {
      if (initialized.contains(field))
        continue;
      auto t = field->getType();
      if (t->isPointerType()) {
        require(!field->hasInClassInitializer() &&
                    ctor->requiresZeroInitialization(),
                "uninitialized raw member");
        emit(ctor, FieldStore{receiver, identity(field), {}, Kind::Raw});
      } else {
        auto element = ctx.getBaseElementType(t);
        require(!field->hasInClassInitializer() &&
                    (element->isArithmeticType() || element->isEnumeralType()),
                "missing implicit member initialization");
      }
    }
    return;
  }
  auto dst = temporary(Kind::Raw);
  emit(ctor, Borrow{dst, object});
  Call op{{}, identity(target), {dst}};
  llvm::SmallVector<const Expr *, 8> expressions(ctor->arg_begin(),
                                                 ctor->arg_end());
  parameters(target, expressions, op);
  emit(ctor, std::move(op));
}

void Lowering::localObject(const VarDecl *v, const Slot &dst) {
  auto type = v->getType();
  auto *init = strip(v->getInit());
  if (libraryValue(type)) {
    libraryInit(type, init);
    emit(init, Allocate{dst});
    return;
  }
  auto *record = type->getAsCXXRecordDecl();
  require(ordinary(record), "unsupported local object layout");
  auto *ctor = dyn_cast_or_null<CXXConstructExpr>(init);
  if (ctor &&
      (ctor->getConstructor()->isUserProvided() || record->getNumBases())) {
    emit(init, Allocate{dst, 0, 0, false, false, true, memberOrder(type)});
    construct(ctor, dst);
    return;
  }
  // Aggregate fields follow declaration order, including implicit zeroes
  // and default member initializers. No user-defined copy is synthesized.
  if (auto *list = dyn_cast_or_null<InitListExpr>(init)) {
    emit(init, Allocate{dst, 0, 0, false, false, true, memberOrder(type)});
    auto aggregate = [&](auto &self, const CXXRecordDecl *r,
                         const InitListExpr *values) -> void {
      require(r->isAggregate() && !explicitDestructor(r),
              "nontrivial aggregate");
      unsigned i = 0;
      if (auto *parent = directBase(r)) {
        require(values->getNumInits(), "missing aggregate base");
        auto *base = strip(values->getInit(i++));
        if (auto *sub = dyn_cast<InitListExpr>(base))
          self(self, parent, sub);
        else if (auto *call = dyn_cast<CXXConstructExpr>(base))
          construct(call, dst);
        else
          throw Unsupported{"unsupported aggregate base"};
      }
      for (auto *member : r->fields()) {
        require(!member->isUnnamedBitField(), "aggregate bit-field");
        auto *value =
            i < values->getNumInits() ? strip(values->getInit(i)) : nullptr;
        ++i;
        if (libraryValue(member->getType())) {
          if (auto *def = dyn_cast_or_null<CXXDefaultInitExpr>(value))
            value = strip(def->getExpr());
          libraryInit(member->getType(), value);
          continue;
        }
        auto k = kind(member->getType());
        if (!value || isa<ImplicitValueInitExpr, CXXScalarValueInitExpr,
                          CXXNullPtrLiteralExpr>(value))
          continue;
        if (k == Kind::Scalar)
          allocationInitializer(value);
        else {
          require(owner(k) || k == Kind::Raw || k == Kind::Weak,
                  "nested aggregate");
          auto src = temporary(k);
          assign(src, value);
          emit(value, FieldStore{dst, identity(member), src, k, owner(k)});
        }
      }
      require(i >= values->getNumInits(), "aggregate element count");
    };
    aggregate(aggregate, record, list);
    return;
  }
  require(ctor && !ctor->getNumArgs() &&
              ctor->getConstructor()->isDefaultConstructor(),
          "unsupported local construction");
  factoryObject(type, 0, ctor->requiresZeroInitialization());
  emit(init, Allocate{dst, 0, 0, false, false, true, memberOrder(type)});
}

void Lowering::destroyRecord(const CXXRecordDecl *record, const Slot &object,
                             const Stmt *site) {
  require(ordinary(record), "unsupported destructor hierarchy");
  // For a CFGBaseDtor the current destructor body has already run. Traverse
  // any implicit layers, stopping at the first real destructor. Its own CFG
  // is responsible for the rest of the chain.
  auto *target = record;
  if (f.destroying && object == receiver && target == specialRecord)
    target = directBase(target);
  while (target && !explicitDestructor(target))
    target = directBase(target);
  if (!target && !f.destroying)
    return; // Edge release order is recorded on the allocated object.
  for (; record != target; record = directBase(record)) {
    llvm::SmallVector<const FieldDecl *, 8> members(record->field_begin(),
                                                    record->field_end());
    for (auto *field : llvm::reverse(members)) {
      auto type = field->getType();
      if (!type.isDestructedType() || libraryValue(type))
        continue;
      auto k = kind(type);
      require(owner(k) || k == Kind::Weak, "unsupported member destruction");
      emit(site, FieldStore{object, identity(field), {}, k, false, true});
    }
  }
  if (!target)
    return;
  auto dst = fresh("<destructor>", Kind::Raw);
  emit(site, Borrow{dst, object});
  emit(site, Call{{}, identity(target->getDestructor()), {dst}});
  emit(site, Release{dst, true});
}

void Lowering::baseDestruction(const CFGBaseDtor &d, const Stmt *site) {
  require(specialRecord && f.destroying && !receiver.empty() &&
              !d.getBaseSpecifier()->isVirtual() &&
              d.getBaseSpecifier() == specialRecord->bases_begin(),
          "unsupported base destruction");
  destroyRecord(directBase(specialRecord), receiver, site);
}

void Lowering::destruction(const VarDecl *v, const Stmt *site) {
  auto s = slot(v);
  auto k = mode(s);
  if (libraryGuard(v->getType())) {
    // The guard borrows the mutex and must still be able to unlock it.
    emit(site, Access{s});
    emit(site, Release{s, true});
    return;
  }
  require(owner(k) || k == Kind::Weak || k == Kind::Pool || k == Kind::Local,
          "unsupported automatic destructor");
  if (k == Kind::Local && !libraryValue(v->getType()))
    destroyRecord(v->getType()->getAsCXXRecordDecl(), s, site);
  emit(site, Release{s, true});
}
} // namespace lifegraph::core::lowering
