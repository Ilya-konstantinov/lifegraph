#include "lifegraph/core/frontend.hpp"
#include "constructors.hpp"
#include "fields.hpp"
#include "shutdown.hpp"

#include <clang/AST/Attr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Index/USRGeneration.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/MemoryBuffer.h>

#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace lifegraph::core {
namespace {
using namespace clang;

struct Unsupported {
  std::string why;
};
void require(bool ok, const char *message) {
  if (!ok)
    throw Unsupported{message};
}

const Expr *strip(const Expr *e) {
  while (e) {
    e = e->IgnoreParenImpCasts();
    if (auto *c = dyn_cast<ExprWithCleanups>(e))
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

class Lowering {
  ASTContext &ctx;
  const Options &options;
  const std::string &source;
  Function f;
  Slot receiver;
  Block *block{};
  std::unordered_map<const VarDecl *, Slot> variables;
  std::string location(SourceLocation loc) const {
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
  std::string identity(const NamedDecl *decl) const {
    llvm::SmallString<128> usr;
    require(!index::generateUSRForDecl(decl, usr),
            "missing declaration identity");
    auto id = usr.str().str();
    if (!decl->isExternallyVisible())
      id += "@tu:" + source;
    return id;
  }
  Kind kind(QualType t) const {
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
        auto *d =
            args.size() == 2 && args[1].getKind() == TemplateArgument::Type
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
  Slot fresh(std::string name, Kind k) {
    auto id = "v" + std::to_string(f.slots.size());
    f.slots.emplace(id, Variable{std::move(name), k});
    return id;
  }
  // Pools are local variables only. Do not admit container arguments,
  // returned containers, custom allocators or copies via kind().
  bool poolType(QualType t) const {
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
  Slot slot(const VarDecl *v) {
    require(v && v->hasLocalStorage(), "non-local storage");
    if (auto it = variables.find(v); it != variables.end())
      return it->second;
    auto k = !isa<ParmVarDecl>(v) && poolType(v->getType())
                 ? Kind::Pool
                 : kind(v->getType());
    auto id = fresh(v->getNameAsString(), k);
    for (auto *attr : v->specific_attrs<AnnotateAttr>())
      if (attr->getAnnotation() == "lifegraph.root")
        f.slots.at(id).root = true;
    variables.emplace(v, id);
    return id;
  }
  Slot ref(const Expr *expr) {
    auto *e = strip(expr);
    require(!isa_and_nonnull<CXXThisExpr, MemberExpr>(e),
            "unmodeled this or member effect");
    auto *r = dyn_cast_or_null<DeclRefExpr>(e);
    require(r, "expected local variable");
    return slot(dyn_cast<VarDecl>(r->getDecl()));
  }
  Kind mode(const Slot &s) const { return f.slots.at(s).kind; }
  Slot handle(const Expr *expr) {
    auto s = pointer(expr);
    require(owner(mode(s)), "expected owning handle");
    return s;
  }
  void emit(const Stmt *s, Operation op) {
    block->instructions.push_back(
        {s ? location(s->getBeginLoc()) : f.location, std::move(op)});
  }
  // Keep materialized pointer values only until the full expression ends.
  std::vector<Slot> temporaries;
  Slot temporary(Kind k) {
    auto dst = fresh("<temporary>", k);
    temporaries.push_back(dst);
    return dst;
  }
  void cleanup(const Stmt *site) {
    while (!temporaries.empty()) {
      emit(site, Release{temporaries.back()});
      temporaries.pop_back();
    }
  }
  Slot pointer(const Expr *expr) {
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
  void borrow(const Expr *site, const Slot &dst, const Expr *object) {
    if (auto *m = dyn_cast<MemberExpr>(strip(object));
        m && (fieldKind(m) == Kind::Unique || fieldKind(m) == Kind::Shared)) {
      // A raw destination observes the unique edge without consuming it.
      emit(site,
           FieldLoad{dst, base(m), identity(m->getMemberDecl()), fieldKind(m)});
      return;
    }
    if (!isa<MemberExpr>(strip(object)) && !poolBack(strip(object))) {
      emit(site, Borrow{dst, handle(object)});
      return;
    }
    // Reading a shared field by reference does not keep its pointee alive
    // through a subsequent call that might reset the field.
    auto src = fresh("<field>", Kind::Shared);
    assign(src, object);
    emit(site, Borrow{dst, src});
    emit(site, Release{src});
  }
  Slot pointee(const Expr *object) {
    if (!isa<MemberExpr>(strip(object)))
      return handle(object);
    auto raw = temporary(Kind::Raw);
    borrow(object, raw, object);
    return raw;
  }
  Slot base(const MemberExpr *m) {
    require(m->isArrow() && isa<FieldDecl>(m->getMemberDecl()) &&
                !cast<FieldDecl>(m->getMemberDecl())->getParent()->isUnion(),
            "unsupported field base");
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
  Kind fieldKind(const MemberExpr *m) const {
    auto k = kind(m->getType());
    require(k == Kind::Shared || k == Kind::Weak || k == Kind::Raw ||
                k == Kind::Unique,
            "unsupported pointer field");
    return k;
  }
  void store(const Expr *lhs, const Expr *rhs) {
    auto *e = strip(lhs);
    if (auto *m = dyn_cast<MemberExpr>(e)) {
      auto k = fieldKind(m);
      Slot src;
      if (rhs && !isa<CXXNullPtrLiteralExpr>(strip(rhs))) {
        auto *move = dyn_cast<CallExpr>(strip(rhs));
        if (k == Kind::Unique && move &&
            standard(move->getDirectCallee(), "move") &&
            move->getNumArgs() == 1 &&
            isa<DeclRefExpr>(strip(move->getArg(0)))) {
          // The move assignment itself consumes the source after evaluating
          // both operands. Do not clear the local before computing the base.
          src = ref(move->getArg(0));
          require(mode(src) == k, "unsupported unique field source");
        } else if (isa<DeclRefExpr>(strip(rhs)) && mode(ref(rhs)) == k) {
          require(k != Kind::Unique, "unique field copy");
          src = ref(rhs);
        } else {
          if (k == Kind::Unique && move &&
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
      emit(e, FieldStore{base(m), identity(m->getMemberDecl()), src, k});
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
  void scalar(const Expr *expr) {
    auto *e = strip(expr);
    if (isa<IntegerLiteral, FloatingLiteral, CharacterLiteral,
            CXXBoolLiteralExpr>(e))
      return;
    if (isa<DeclRefExpr>(e)) {
      require(mode(ref(e)) == Kind::Scalar, "unmodeled pointer conversion");
      return;
    }
    if (auto *b = dyn_cast<BinaryOperator>(e)) {
      require(!b->isLogicalOp() && !b->isCommaOp(),
              "compound control expression");
      scalar(b->getRHS());
      scalar(b->getLHS());
      return;
    }
    if (auto *u = dyn_cast<UnaryOperator>(e)) {
      if (u->getOpcode() == UO_Deref) {
        require(kind(u->getType()) == Kind::Scalar, "non-scalar dereference");
        emit(e, Access{pointer(u->getSubExpr())});
      } else {
        require(u->getOpcode() != UO_AddrOf, "address escape");
        scalar(u->getSubExpr());
      }
      return;
    }
    if (auto *m = dyn_cast<MemberExpr>(e)) {
      require(kind(m->getType()) == Kind::Scalar, "unmodeled member");
      emit(e, Access{base(m)});
      return;
    }
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(e)) {
      require(op->getOperator() == OO_Star && op->getNumArgs() == 1 &&
                  kind(e->getType()) == Kind::Scalar,
              "unsupported operator");
      emit(e, Access{pointee(op->getArg(0))});
      return;
    }
    throw Unsupported{"unmodeled scalar expression"};
  }

  void call(const CallExpr *c, Slot dst) {
    auto *target = c->getDirectCallee();
    require(target && !target->isVariadic() &&
                target->getNumParams() == c->getNumArgs(),
            "indirect or unsupported call");
    auto k = kind(target->getReturnType());
    require(dst.empty() ? k == Kind::Void : mode(dst) == k,
            "unsupported call result");
    Call op{dst, identity(target), {}};
    if (auto *method = dyn_cast<CXXMethodDecl>(target);
        method && !method->isStatic()) {
      auto *member = dyn_cast<CXXMemberCallExpr>(c);
      require(member && (!method->isVirtual() || method->hasAttr<FinalAttr>() ||
                         method->getParent()->hasAttr<FinalAttr>()),
              "unresolved virtual dispatch");
      auto *object = strip(member->getImplicitObjectArgument());
      Slot address;
      if (auto *arrow = dyn_cast<CXXOperatorCallExpr>(object);
          arrow && arrow->getOperator() == OO_Arrow &&
          arrow->getNumArgs() == 1) {
        address = temporary(Kind::Raw);
        borrow(c, address, arrow->getArg(0));
      } else
        address = pointer(object);
      require(mode(address) == Kind::Raw, "expected pointer receiver");
      emit(c, Access{address});
      op.args.push_back(address);
    }
    const auto start = block->instructions.size();
    unsigned evaluated = 0;
    for (unsigned i = 0; i < c->getNumArgs(); ++i) {
      auto *arg = strip(c->getArg(i));
      auto expected = kind(target->getParamDecl(i)->getType());
      if (!isa<IntegerLiteral, FloatingLiteral, CharacterLiteral,
               CXXBoolLiteralExpr, CXXNullPtrLiteralExpr, DeclRefExpr>(arg))
        ++evaluated;
      if (expected == Kind::Unique) {
        require(!isa<CXXMethodDecl>(target) && !isa<DeclRefExpr>(arg),
                "unsupported unique argument");
        // Materialize the by-value parameter separately. Call consumes this
        // slot even when its result overwrites the original source variable.
        auto temp = temporary(Kind::Unique);
        assign(temp, arg);
        op.args.push_back(temp);
      } else if (expected == Kind::Scalar) {
        scalar(arg);
        op.args.emplace_back();
      } else if (isa<DeclRefExpr>(arg)) {
        auto s = ref(arg);
        require(mode(s) == expected, "argument mode mismatch");
        op.args.push_back(s);
      } else if (isa<CallExpr, MemberExpr>(arg) && expected == Kind::Raw) {
        auto temp = temporary(Kind::Raw);
        assign(temp, arg);
        op.args.push_back(temp);
      } else if (auto *copy = dyn_cast<CXXConstructExpr>(arg);
                 copy && copy->getConstructor()->isCopyConstructor() &&
                 copy->getNumArgs() == 1 && expected == Kind::Shared) {
        op.args.push_back(handle(copy->getArg(0)));
      } else
        throw Unsupported{"unmodeled argument"};
    }
    // Argument order is unspecified. A nested call or ownership transfer can
    // change what another evaluated argument sees (e.g. move(p), p.get()).
    if (evaluated > 1) {
      for (auto i = start; i < block->instructions.size(); ++i) {
        const auto &effect = block->instructions[i].op;
        auto *load = std::get_if<FieldLoad>(&effect);
        if (std::holds_alternative<Call>(effect) ||
            std::holds_alternative<Transfer>(effect) ||
            (load && mode(load->dst) == Kind::Unique)) {
          block->instructions.resize(start);
          throw Unsupported{"order-dependent arguments"};
        }
      }
    }
    emit(c, std::move(op));
  }

  // An initializer can dereference a borrow without side effects. Preserve
  // those reads rather than relying on Expr::HasSideEffects.
  void allocationInitializer(const Expr *expr) {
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
  void factoryObject(QualType object, unsigned args,
                     bool valueInit = true) const {
    if (object->isArithmeticType() || object->isEnumeralType())
      return;
    auto *r = object->getAsCXXRecordDecl();
    require(r && r->hasDefinition() && !r->isUnion() &&
                !r->isInStdNamespace() && !r->getNumVBases() &&
                r->getNumBases() <= 1 && !args &&
                (!r->getDestructor() || r->getDestructor()->isImplicit() ||
                 r->getDestructor()->isDefaulted()),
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
      auto k = kind(field->getType());
      require(k == Kind::Scalar || k == Kind::Raw || k == Kind::Weak ||
                  k == Kind::Unique ||
                  (k == Kind::Shared &&
                   field->getType()->getAsCXXRecordDecl()->isInStdNamespace()),
              "unsupported aggregate field");
      auto *init =
          strip(initializers.contains(field) ? initializers.at(field)
                                             : field->getInClassInitializer());
      if (!init) {
        require(valueInit || k != Kind::Raw, "uninitialized pointer field");
        continue;
      }
      if (auto *list = dyn_cast<InitListExpr>(init);
          list && !list->getNumInits())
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

  bool poolBack(const Expr *e) const {
    auto *m = dyn_cast<CXXMemberCallExpr>(e);
    auto *fn = m ? m->getMethodDecl() : nullptr;
    return fn && fn->getIdentifier() && fn->getName() == "back" &&
           m->getNumArgs() == 0 &&
           poolType(strip(m->getImplicitObjectArgument())->getType());
  }
  void poolMutation(const CXXMemberCallExpr *m) {
    auto pool = ref(m->getImplicitObjectArgument());
    auto *fn = m->getMethodDecl();
    require(mode(pool) == Kind::Pool && fn && fn->getIdentifier(),
            "unsupported pool mutation");
    auto name = fn->getName();
    if (name == "push_back" && m->getNumArgs() == 1) {
      auto src = ref(m->getArg(0));
      require(mode(src) == Kind::Shared &&
                  fn->getParamDecl(0)->getType()->isLValueReferenceType(),
              "expected shared lvalue");
      emit(m, PoolOp{pool, PoolAction::Push, src});
      return;
    }
    require(!m->getNumArgs() && (name == "pop_back" || name == "clear"),
            "unsupported pool operation");
    emit(m, PoolOp{pool,
                   name == "clear" ? PoolAction::Clear : PoolAction::Pop,
                   {}});
  }

  void assign(Slot dst, const Expr *expr) {
    const auto k = mode(dst);
    auto *e = strip(expr);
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
      auto *m = dyn_cast<MemberExpr>(strip(addr->getSubExpr()));
      require(m && kind(m->getType()) == Kind::Scalar, "unsupported subobject");
      auto source = base(m);
      emit(e, Access{source});
      emit(e, Borrow{dst, source, identity(m->getMemberDecl())});
      return;
    }
    if (isa<CXXNullPtrLiteralExpr>(e)) {
      emit(e, Release{dst});
      return;
    }
    if (auto *ctor = dyn_cast<CXXConstructExpr>(e)) {
      require(owner(k) || k == Kind::Weak, "unmodeled constructor");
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
      if (ctor->getConstructor()->isMoveConstructor() &&
          isa<DeclRefExpr>(arg)) {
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
        require(field == k && k != Kind::Unique,
                "unsupported field conversion");
        emit(e, FieldLoad{dst, base(m), identity(m->getMemberDecl()),
                          fieldKind(m)});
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
      require(k == Kind::Raw && !n->isArray() && !n->getNumPlacementArgs() &&
                  !n->shouldNullCheckAllocation() &&
                  n->getAllocatedType().isTrivialType(ctx),
              "nontrivial allocation");
      if (n->hasInitializer())
        allocationInitializer(n->getInitializer());
      auto layout = ctx.getTypeInfoInChars(n->getAllocatedType());
      emit(e,
           Allocate{dst, static_cast<std::uint64_t>(layout.Width.getQuantity()),
                    static_cast<std::uint64_t>(layout.Align.getQuantity())});
      return;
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
      if (k == Kind::Shared && poolBack(m)) {
        auto pool = ref(m->getImplicitObjectArgument());
        require(mode(pool) == Kind::Pool, "expected local pool");
        emit(m, PoolOp{pool, PoolAction::Back, dst});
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
        if (auto *m = dyn_cast<MemberExpr>(strip(c->getArg(0)))) {
          require(k == Kind::Unique && fieldKind(m) == k,
                  "unsupported field move");
          emit(e, FieldLoad{dst, base(m), identity(m->getMemberDecl()),
                            fieldKind(m)});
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
        factoryObject(object, c->getNumArgs());
        for (auto *arg : c->arguments())
          scalar(arg);
        emit(e, Allocate{dst});
        return;
      }
      call(c, dst);
      return;
    }
    throw Unsupported{"unmodeled initializer"};
  }
  void statement(const Stmt *s) {
    if (auto *d = dyn_cast<DeclStmt>(s)) {
      require(d->isSingleDecl(), "compound declaration");
      auto *v = dyn_cast<VarDecl>(d->getSingleDecl());
      auto dst = slot(v);
      if (v->hasInit())
        assign(dst, v->getInit());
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
      require(!del->isArrayForm() && !del->getDestroyedType().isNull() &&
                  del->getDestroyedType().isTrivialType(ctx),
              "nontrivial delete");
      emit(e, Destroy{pointer(del->getArgument())});
      return;
    }
    if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
      auto *method = m->getMethodDecl();
      if (method && !method->getParent()->isInStdNamespace() &&
          !isa<ClassTemplateSpecializationDecl>(method->getParent())) {
        call(m, {});
        return;
      }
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
      require(op->getOperator() == OO_Equal && op->getNumArgs() == 2,
              "unmodeled operator");
      store(op->getArg(0), op->getArg(1));
      return;
    }
    if (auto *c = dyn_cast<CallExpr>(e)) {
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

  void lowerBlock(const CFGBlock &b) {
    block = &f.blocks[b.getBlockID()];
    // Clang may list both an initializer's nested calls and the declaration
    // itself. Lower each expression once through its full statement.
    std::unordered_set<const Stmt *> nested;
    auto mark = [&](auto &self, const Stmt *s) -> void {
      for (auto *child : s->children())
        if (child && nested.insert(child).second)
          self(self, child);
    };
    for (auto element : b)
      if (auto item = element.getAs<CFGStmt>())
        mark(mark, item->getStmt());
    auto *term = b.getTerminatorStmt();
    auto *cond = dyn_cast_or_null<Expr>(b.getTerminatorCondition(false));
    if (cond) {
      nested.insert(cond);
      mark(mark, cond);
    }
    const Stmt *site = nullptr;
    try {
      for (auto element : b) {
        if (auto item = element.getAs<CFGStmt>()) {
          site = item->getStmt();
          if (!nested.contains(site)) {
            statement(site);
            cleanup(site);
          }
        } else if (auto d = element.getAs<CFGAutomaticObjDtor>()) {
          site = d->getTriggerStmt();
          auto s = slot(d->getVarDecl());
          require(owner(mode(s)) || mode(s) == Kind::Weak ||
                      mode(s) == Kind::Pool,
                  "unmodeled destructor");
          emit(site, Release{s, true});
        } else if (auto life = element.getAs<CFGLifetimeEnds>()) {
          // Explicit handle contracts can describe otherwise trivial wrappers.
          // Their lifetimes end at scope exit even without a C++ destructor.
          auto *v = life->getVarDecl();
          if (!v->needsDestruction(ctx) && owner(kind(v->getType())))
            emit(life->getTriggerStmt(), Release{slot(v), true});
        } else if (!element.getAs<CFGDeleteDtor>())
          throw Unsupported{"unsupported CFG cleanup"};
      }
      site = term;
      require(
          !term ||
              isa<IfStmt, WhileStmt, DoStmt, ForStmt, BreakStmt, ContinueStmt>(
                  term),
          "unmodeled control flow");
      bool invert = false;
      if (cond) {
        auto *e = strip(cond);
        if (auto *u = dyn_cast<UnaryOperator>(e);
            u && u->getOpcode() == UO_LNot) {
          invert = true;
          e = strip(u->getSubExpr());
        }
        if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
          require(isa_and_nonnull<CXXConversionDecl>(m->getMethodDecl()),
                  "unsupported condition");
          block->condition = pointee(m->getImplicitObjectArgument());
        } else if (e->getType()->isPointerType())
          block->condition = pointer(e);
        else
          scalar(e);
      }
      if (!temporaries.empty()) {
        if (!block->condition.empty()) {
          auto truth = fresh("<condition>", Kind::Raw);
          emit(term, Borrow{truth, block->condition});
          block->condition = truth;
        }
        cleanup(term);
      }
      for (auto edge : b.succs())
        if (auto *next = edge.getReachableBlock())
          block->successors.push_back(next->getBlockID());
      if (block->successors.size() != 2)
        block->condition.clear();
      else if (invert && !block->condition.empty())
        std::swap(block->successors[0], block->successors[1]);
    } catch (const Unsupported &err) {
      temporaries.clear();
      block->condition.clear();
      block->successors.clear();
      emit(site, UnknownEffect{err.why});
    }
  }

public:
  Lowering(ASTContext &ctx, const Options &opts, const std::string &source)
      : ctx(ctx), options(opts), source(source) {}
  Function run(const FunctionDecl *fn) {
    f.name = fn->getQualifiedNameAsString();
    f.location = location(fn->getLocation());
    f.id = identity(fn);
    try {
      if (auto *method = dyn_cast<CXXMethodDecl>(fn)) {
        require(!isa<CXXConstructorDecl, CXXDestructorDecl>(method),
                "unmodeled subobject construction or destruction");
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
      CFG::BuildOptions opts;
      opts.AddImplicitDtors = true;
      opts.AddLifetime = true;
      auto cfg = CFG::buildCFG(fn, fn->getBody(), &ctx, opts);
      require(bool(cfg), "CFG construction failed");
      f.entry = cfg->getEntry().getBlockID();
      for (auto *b : *cfg)
        lowerBlock(*b);
    } catch (const Unsupported &e) {
      f.blocks.clear();
      block = &f.blocks[f.entry];
      emit(nullptr, UnknownEffect{e.why});
    }
    return std::move(f);
  }
};
} // namespace

std::vector<Function> extract(const std::string &absoluteSource,
                              const std::vector<std::string> &flags,
                              const Options &options, Extraction *facts) {
  auto contents = llvm::MemoryBuffer::getFile(absoluteSource);
  if (!contents)
    throw std::runtime_error("Cannot read " + absoluteSource);
  auto unit = tooling::buildASTFromCodeWithArgs((*contents)->getBuffer(), flags,
                                                absoluteSource, "clang++");
  if (!unit || unit->getDiagnostics().hasErrorOccurred())
    throw std::runtime_error("Cannot parse " + absoluteSource);
  auto &ctx = unit->getASTContext();
  std::vector<Function> output;
  auto visit = [&](auto &self, const DeclContext *dc) -> void {
    for (auto *decl : dc->decls()) {
      if (decl->isImplicit() ||
          ctx.getSourceManager().isInSystemHeader(decl->getLocation()))
        continue;
      if (isa<NamespaceDecl, LinkageSpecDecl>(decl))
        self(self, cast<DeclContext>(decl));
      // Out-of-line definitions occur in their lexical namespace. Only
      // visit concrete records for the bodies defined inside the class.
      if (auto *record = dyn_cast<CXXRecordDecl>(decl);
          record && record->isThisDeclarationADefinition() &&
          !record->isDependentContext() && !record->isLambda() &&
          !isa<ClassTemplateSpecializationDecl>(record)) {
        if (facts)
          facts->graphFacts.types.push_back(
              fields(record, options, absoluteSource));
        self(self, record);
      }
      auto *fn = dyn_cast<FunctionDecl>(decl);
      if (!fn || !fn->doesThisDeclarationHaveABody() ||
          fn->isDependentContext() ||
          fn->getTemplatedKind() != FunctionDecl::TK_NonTemplate)
        continue;
      try {
        output.push_back(Lowering(ctx, options, absoluteSource).run(fn));
        if (facts) {
          if (auto *ctor = dyn_cast<CXXConstructorDecl>(fn)) {
            auto entries = constructorFacts(ctor, absoluteSource);
            facts->constructors.insert(facts->constructors.end(),
                                       entries.begin(), entries.end());
          } else if (fn->getReturnType()->isVoidType()) {
            if (auto protocol = shutdown(fn))
              facts->protocols.emplace(output.back().id, std::move(*protocol));
          }
        }
      } catch (const Unsupported &e) {
        throw std::runtime_error(e.why + " in " + absoluteSource);
      }
    }
  };
  visit(visit, ctx.getTranslationUnitDecl());
  return output;
}
} // namespace lifegraph::core
