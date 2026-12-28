#include "lowering.hpp"
#include <clang/Basic/SourceManager.h>

namespace lifegraph::core::lowering {
namespace {
using Specialization = ClassTemplateSpecializationDecl;

bool systemDeclaration(const Decl *decl) {
  return decl && decl->getASTContext().getSourceManager().isInSystemHeader(
                     decl->getLocation());
}

// Require a concrete instantiation of a standard template. A declaration
// contributed by the project, even in namespace std, is outside this model.
const Specialization *standardType(QualType t, llvm::StringRef name,
                                   unsigned arity) {
  if (t.isNull() || t.isVolatileQualified())
    return nullptr;
  auto *record = dyn_cast_or_null<Specialization>(t->getAsCXXRecordDecl());
  if (!record)
    return nullptr;
  auto *tpl = record->getSpecializedTemplate();
  if (!tpl->isInStdNamespace() || tpl->getName() != name ||
      !systemDeclaration(tpl) || !systemDeclaration(record) ||
      (record->getDefinition() && !systemDeclaration(record->getDefinition())))
    return nullptr;
  const auto &args = record->getTemplateArgs();
  if (args.size() != arity)
    return nullptr;
  for (const auto &arg : args.asArray())
    if (arg.getKind() != TemplateArgument::Type)
      return nullptr;
  return record;
}

bool unaryType(QualType t, llvm::StringRef name, QualType element) {
  auto *record = standardType(t, name, 1);
  return record && !t.hasQualifiers() &&
         record->getTemplateArgs()[0].getAsType().getCanonicalType() == element;
}

bool standardMutex(QualType t) {
  if (t.isNull() || t.isVolatileQualified())
    return false;
  auto *r = t->getAsCXXRecordDecl();
  return r && r->getIdentifier() && r->getName() == "mutex" &&
         r->isInStdNamespace() && !isa<Specialization>(r) &&
         systemDeclaration(r->getCanonicalDecl()) &&
         systemDeclaration(r->getDefinition());
}
} // namespace

bool Lowering::libraryGuard(QualType t) const {
  if (t.isNull())
    return false;
  auto *r = standardType(t.getCanonicalType(), "lock_guard", 1);
  if (!r)
    return false;
  auto mutex = r->getTemplateArgs()[0].getAsType();
  return standardMutex(mutex) && !mutex.hasQualifiers();
}

void Lowering::initializeGuard(const VarDecl *v, const Slot &dst) {
  auto *ctor = dyn_cast_or_null<CXXConstructExpr>(strip(v->getInit()));
  require(ctor && ctor->getNumArgs() == 1 &&
              ctx.hasSameUnqualifiedType(ctor->getType(), v->getType()),
          "expected direct lock guard construction");
  auto *fn = ctor->getConstructor();
  require(systemDeclaration(fn) && !fn->isVariadic() &&
              fn->getNumParams() == 1 &&
              systemDeclaration(fn->getParent()->getDestructor()),
          "unsupported lock guard constructor or destructor");
  auto parameter = fn->getParamDecl(0)->getType();
  auto *arg = strip(ctor->getArg(0));
  require(parameter->isLValueReferenceType() && arg && arg->isLValue() &&
              standardMutex(arg->getType()) &&
              ctx.hasSameType(parameter->getPointeeType(), arg->getType()),
          "expected mutable standard mutex");

  // The slot models only the borrow. No lock state, ownership or ordering
  // between threads is inferred from this access.
  if (auto *m = dyn_cast<MemberExpr>(arg)) {
    auto *field = dyn_cast<FieldDecl>(m->getMemberDecl());
    require(field && standardMutex(field->getType()),
            "expected mutex field held by value");
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(strip(m->getBase())))
      require(systemDeclaration(op->getDirectCallee()),
              "unsupported mutex receiver operator");
    emit(ctor, Borrow{dst, base(m), identity(field)});
  } else {
    require(isa<DeclRefExpr, UnaryOperator>(arg),
            "unsupported mutex expression");
    emit(ctor, Borrow{dst, address(arg)});
  }
  emit(ctor, Access{dst});
}

bool Lowering::libraryView(QualType t) const {
  if (t.isNull())
    return false;
  auto *r = standardType(t.getCanonicalType(), "basic_string_view", 2);
  if (!r)
    return false;
  const auto &args = r->getTemplateArgs();
  return ctx.hasSameType(args[0].getAsType(), ctx.CharTy) &&
         unaryType(args[1].getAsType(), "char_traits", ctx.CharTy);
}

// A by-value view slot denotes the borrowed character range. Its address
// cannot stand for the address of the descriptor or an arbitrary conversion.
Slot Lowering::viewSource(const Expr *e) {
  e = strip(e);
  require(e && libraryView(e->getType()), "unsupported string view source");
  if (auto *copy = dyn_cast<CXXConstructExpr>(e)) {
    auto *ctor = copy->getConstructor();
    require(copy->getNumArgs() == 1 && ctor->getNumParams() == 1 &&
                ctor->isCopyConstructor() && ctor->isTrivial() &&
                systemDeclaration(ctor),
            "expected string view copy");
    e = strip(copy->getArg(0));
  }
  auto *decl = dyn_cast_or_null<DeclRefExpr>(e);
  require(decl && !decl->refersToEnclosingVariableOrCapture() &&
              libraryView(decl->getDecl()->getType()),
          "expected local string view or value parameter");
  auto src = ref(e);
  require(mode(src) == Kind::Raw && !f.slots.at(src).reference,
          "unsupported string view borrow");
  return src;
}

bool Lowering::viewIndex(const CXXOperatorCallExpr *op) {
  if (op->getOperator() != OO_Subscript || op->getNumArgs() != 2 ||
      !libraryView(op->getArg(0)->getType()))
    return false;
  auto *method = dyn_cast_or_null<CXXMethodDecl>(op->getDirectCallee());
  require(method && systemDeclaration(method) && method->isConst() &&
              !method->isVolatile() && !method->isStatic() &&
              !method->isVirtual() && !method->isVariadic() &&
              method->getNumParams() == 1 &&
              ctx.hasSameType(method->getParamDecl(0)->getType(),
                              ctx.getSizeType()) &&
              method->getReturnType()->isLValueReferenceType() &&
              ctx.hasSameType(method->getReturnType()->getPointeeType(),
                              QualType(ctx.CharTy).withConst()),
          "unsupported string view operator");
  auto range = viewSource(op->getArg(0));
  scalar(op->getArg(1));
  emit(op, Access{range});
  return true;
}

bool Lowering::libraryValue(QualType t) const {
  if (t.isNull())
    return false;
  t = t.getCanonicalType();
  if (standardMutex(t))
    return true;
  if (auto *r = standardType(t, "basic_string", 3)) {
    const auto &args = r->getTemplateArgs();
    return ctx.hasSameType(args[0].getAsType(), ctx.CharTy) &&
           unaryType(args[1].getAsType(), "char_traits", ctx.CharTy) &&
           unaryType(args[2].getAsType(), "allocator", ctx.CharTy);
  }
  if (auto *r = standardType(t, "vector", 2)) {
    const auto &args = r->getTemplateArgs();
    auto element = args[0].getAsType().getCanonicalType();
    return !element.hasQualifiers() && element->isBuiltinType() &&
           element->isArithmeticType() &&
           unaryType(args[1].getAsType(), "allocator", element);
  }
  return false;
}

void Lowering::libraryInit(QualType type, const Expr *e) const {
  require(libraryValue(type), "unsupported library value");
  // A missing initializer denotes implicit default construction of a field.
  e = strip(e);
  if (!e)
    return;
  require(ctx.hasSameUnqualifiedType(type, e->getType()),
          "library initializer conversion");
  if (isa<ImplicitValueInitExpr>(e))
    return;
  if (auto *list = dyn_cast<InitListExpr>(e); list && !list->getNumInits())
    return;
  auto *ctor = dyn_cast<CXXConstructExpr>(e);
  require(ctor && !ctor->getNumArgs() &&
              ctor->getConstructor()->isDefaultConstructor() &&
              !ctor->getConstructor()->getNumParams() &&
              !ctor->getConstructor()->isVariadic() &&
              systemDeclaration(ctor->getConstructor()),
          "expected empty library construction");
}

bool Lowering::libraryCall(const CXXMemberCallExpr *m) {
  auto *method = m->getMethodDecl();
  if (!method || !method->getIdentifier() || method->isStatic() ||
      !method->isConst() || method->isVolatile() || method->isVirtual() ||
      method->isVariadic() || method->getNumParams() || m->getNumArgs() ||
      !systemDeclaration(method))
    return false;
  auto name = method->getName();
  if (name != "empty" && name != "size" && name != "length" &&
      name != "capacity" && name != "max_size")
    return false;
  auto *object = strip(m->getImplicitObjectArgument());
  if (!object)
    return false;
  auto type = object->getType();
  bool pointerReceiver = type->isPointerType();
  if (pointerReceiver)
    type = type->getPointeeType();
  bool view = libraryView(type);
  if ((!view && !libraryValue(type)) ||
      type->getAsCXXRecordDecl()->getCanonicalDecl() !=
          method->getParent()->getCanonicalDecl() ||
      (!view && name == "length" && !standardType(type, "basic_string", 3)) ||
      !ctx.hasSameType(method->getReturnType(), name == "empty"
                                                    ? QualType(ctx.BoolTy)
                                                    : ctx.getSizeType()))
    return false;
  if (view) {
    require(!pointerReceiver &&
                (name == "size" || name == "length" || name == "empty"),
            "unsupported string view query");
    // Validate the source, without reading any characters.
    viewSource(object);
    return true;
  }

  // Preserve evaluation and lifetime checks on the receiver. The query
  // supplies no numeric fact and creates no alias of the backing storage.
  Slot src;
  if (pointerReceiver) {
    src = pointer(object);
  } else if (auto *member = dyn_cast<MemberExpr>(object)) {
    auto *field = dyn_cast<FieldDecl>(member->getMemberDecl());
    require(field && !field->getType()->isReferenceType(),
            "library value through reference field");
    src = base(member);
  } else {
    src = address(object);
  }
  require(mode(src) == Kind::Raw || owner(mode(src)),
          "unsupported library receiver");
  emit(m, Access{src});
  return true;
}
} // namespace lifegraph::core::lowering
