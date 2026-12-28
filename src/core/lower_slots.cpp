#include "lowering.hpp"
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>

namespace lifegraph::core::lowering {
void require(bool ok, const char *message) {
  if (!ok)
    throw Unsupported{message};
}

const Expr *strip(const Expr *e) {
  while (e) {
    e = e->IgnoreParenImpCasts();
    if (auto *d = dyn_cast<CXXDefaultInitExpr>(e))
      e = d->getExpr();
    else if (auto *c = dyn_cast<ExprWithCleanups>(e))
      e = c->getSubExpr();
    else if (auto *t = dyn_cast<CXXBindTemporaryExpr>(e))
      e = t->getSubExpr();
    else if (auto *m = dyn_cast<MaterializeTemporaryExpr>(e))
      e = m->getSubExpr();
    else
      break;
  }
  return e;
}

bool owner(Kind k) { return k == Kind::Shared || k == Kind::Unique; }
bool standard(const FunctionDecl *fn, llvm::StringRef name) {
  return fn && fn->isInStdNamespace() && fn->getIdentifier() &&
         fn->getName() == name;
}

std::string Lowering::location(SourceLocation loc) const {
  auto &sm = ctx.getSourceManager();
  loc = sm.getExpansionLoc(loc);
  if (loc.isInvalid())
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

std::string Lowering::identity(const NamedDecl *decl) const {
  llvm::SmallString<128> usr;
  require(!index::generateUSRForDecl(decl, usr),
          "missing declaration identity");
  auto id = usr.str().str();
  if (!decl->isExternallyVisible())
    id += "@tu:" + source;
  return id;
}

Kind Lowering::kind(QualType t) const {
  t = t.getCanonicalType();
  require(!t.isVolatileQualified(), "volatile object");
  if (t->isVoidType())
    return Kind::Void;
  if (t->isPointerType())
    return Kind::Raw;
  if (t->isArithmeticType() || t->isEnumeralType())
    return Kind::Scalar;
  if (auto *r = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl())) {
    auto *tpl = r->getSpecializedTemplate();
    if (tpl->isInStdNamespace() && tpl->getName() == "shared_ptr")
      return Kind::Shared;
    if (tpl->isInStdNamespace() && tpl->getName() == "weak_ptr")
      return Kind::Weak;
    if (tpl->isInStdNamespace() && tpl->getName() == "unique_ptr") {
      auto &args = r->getTemplateArgs();
      auto *d = args.size() == 2 && args[1].getKind() == TemplateArgument::Type
                    ? args[1].getAsType()->getAsCXXRecordDecl()
                    : nullptr;
      require(d && d->isInStdNamespace() && d->getName() == "default_delete",
              "custom unique deleter");
      return Kind::Unique;
    }
    if (options.sharedTypes.contains(tpl->getQualifiedNameAsString()))
      return Kind::Shared;
  }
  throw Unsupported{"unsupported type: " + t.getAsString()};
}

Slot Lowering::fresh(std::string name, Kind k) {
  auto id = "v" + std::to_string(nextSlot++);
  f.slots.emplace(id, Variable{std::move(name), k});
  return id;
}
// Pools are local variables only. Do not admit container arguments,
// returned containers, custom allocators or copies via kind().
bool Lowering::poolType(QualType t) const {
  t = t.getCanonicalType();
  auto *r = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      t->getAsCXXRecordDecl());
  if (!r || !r->isInStdNamespace() || r->getName() != "vector" ||
      t.isVolatileQualified())
    return false;
  const auto &args = r->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != TemplateArgument::Type ||
      args[1].getKind() != TemplateArgument::Type)
    return false;
  auto element = args[0].getAsType();
  auto *alloc = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      args[1].getAsType()->getAsCXXRecordDecl());
  return alloc && alloc->isInStdNamespace() &&
         alloc->getName() == "allocator" && kind(element) == Kind::Shared &&
         element->getAsCXXRecordDecl()->isInStdNamespace();
}

Kind Lowering::parameterType(QualType t) const {
  if (libraryView(t))
    return Kind::Raw;
  if (t->isLValueReferenceType()) {
    auto object = t->getPointeeType().getCanonicalType();
    require(!libraryGuard(object), "reference to lock guard");
    require(!libraryView(object), "reference to string view descriptor");
    require(!object.isVolatileQualified(), "volatile reference");
    if (auto *spec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
            object->getAsCXXRecordDecl())) {
      auto *tpl = spec->getSpecializedTemplate();
      if ((tpl->isInStdNamespace() &&
           (tpl->getName() == "shared_ptr" || tpl->getName() == "unique_ptr" ||
            tpl->getName() == "weak_ptr")) ||
          options.sharedTypes.contains(tpl->getQualifiedNameAsString())) {
        require(object.isConstQualified(), "mutable owner reference");
        return kind(object);
      }
    }
    require(object->isRecordType() || object->isArithmeticType() ||
                object->isEnumeralType(),
            "unsupported reference type");
    return Kind::Raw;
  }
  return kind(t);
}

Slot Lowering::slot(const VarDecl *v) {
  require(v && v->hasLocalStorage(), "non-local storage");
  if (auto it = variables.find(v); it != variables.end())
    return it->second;
  const auto type = v->getType();
  Kind k;
  if (isa<ParmVarDecl>(v) || type->isLValueReferenceType())
    k = parameterType(type);
  else if (libraryGuard(type) || libraryView(type))
    k = Kind::Raw;
  else if (libraryValue(type))
    k = Kind::Local;
  else if (poolType(type))
    k = Kind::Pool;
  else if (auto *r = type->getAsCXXRecordDecl();
           r && !r->isInStdNamespace() &&
           !isa<ClassTemplateSpecializationDecl>(r) &&
           !type.isVolatileQualified())
    k = Kind::Local;
  else
    k = kind(type);
  Slot id;
  if (auto it = reserved.find(v); it != reserved.end()) {
    id = it->second;
    f.slots.emplace(id, Variable{v->getNameAsString(), k});
  } else
    id = fresh(v->getNameAsString(), k);
  f.slots.at(id).reference = type->isLValueReferenceType();
  for (auto *attr : v->specific_attrs<AnnotateAttr>())
    if (attr->getAnnotation() == "lifegraph.root")
      f.slots.at(id).root = true;
  variables.emplace(v, id);
  return id;
}

Slot Lowering::ref(const Expr *expr) {
  auto *e = strip(expr);
  require(!isa_and_nonnull<CXXThisExpr, MemberExpr>(e),
          "unmodeled this or member effect");
  auto *r = dyn_cast_or_null<DeclRefExpr>(e);
  require(r, "expected local variable");
  require(!libraryGuard(r->getDecl()->getType()), "lock guard escapes scope");
  return slot(dyn_cast<VarDecl>(r->getDecl()));
}

Kind Lowering::mode(const Slot &s) const { return f.slots.at(s).kind; }

Slot Lowering::handle(const Expr *expr) {
  auto s = pointer(expr);
  require(owner(mode(s)), "expected owning handle");
  return s;
}

void Lowering::emit(const Stmt *s, Operation op) {
  block->instructions.push_back(
      {s ? location(s->getBeginLoc()) : f.location, std::move(op)});
}

Slot Lowering::temporary(Kind k) {
  auto dst = fresh("<temporary>", k);
  temporaries.push_back(dst);
  return dst;
}

void Lowering::cleanup(const Stmt *site) {
  while (!temporaries.empty()) {
    emit(site, Release{temporaries.back()});
    temporaries.pop_back();
  }
}

} // namespace lifegraph::core::lowering
