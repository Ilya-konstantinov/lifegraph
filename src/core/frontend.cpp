#include "lifegraph/core/frontend.hpp"
#include "fields.hpp"
#include "snapshot.hpp"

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
  std::string identity(const FunctionDecl *fn) const {
    llvm::SmallString<128> usr;
    require(!index::generateUSRForDecl(fn, usr),
            "missing declaration identity");
    auto id = usr.str().str();
    if (!fn->isExternallyVisible())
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
  Slot slot(const VarDecl *v) {
    require(v && v->hasLocalStorage(), "non-local storage");
    if (auto it = variables.find(v); it != variables.end())
      return it->second;
    auto id = fresh(v->getNameAsString(), kind(v->getType()));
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
    auto s = ref(expr);
    require(owner(mode(s)), "expected owning handle");
    return s;
  }
  void emit(const Stmt *s, Operation op) {
    block->instructions.push_back(
        {s ? location(s->getBeginLoc()) : f.location, std::move(op)});
  }
  // Accept field reads/writes only for scalar values reached directly via a
  // handle. Storing another pointer would need a field-sensitive heap model.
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
        emit(e, Access{ref(u->getSubExpr())});
      } else {
        require(u->getOpcode() != UO_AddrOf, "address escape");
        scalar(u->getSubExpr());
      }
      return;
    }
    if (auto *m = dyn_cast<MemberExpr>(e)) {
      require(m->isArrow() && isa<FieldDecl>(m->getMemberDecl()) &&
                  kind(m->getType()) == Kind::Scalar,
              "unmodeled member");
      auto *base = strip(m->getBase());
      if (auto *op = dyn_cast<CXXOperatorCallExpr>(base)) {
        require(op->getOperator() == OO_Arrow && op->getNumArgs() == 1,
                "unsupported arrow");
        emit(e, Access{handle(op->getArg(0))});
      } else {
        auto s = ref(base);
        require(mode(s) == Kind::Raw, "expected raw pointer");
        emit(e, Access{s});
      }
      return;
    }
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(e)) {
      require(op->getOperator() == OO_Star && op->getNumArgs() == 1 &&
                  kind(e->getType()) == Kind::Scalar,
              "unsupported operator");
      emit(e, Access{handle(op->getArg(0))});
      return;
    }
    throw Unsupported{"unmodeled scalar expression"};
  }

  void call(const CallExpr *c, Slot dst) {
    auto *target = c->getDirectCallee();
    require(target && !isa<CXXMethodDecl>(target) && !target->isVariadic() &&
                target->getNumParams() == c->getNumArgs(),
            "indirect or unsupported call");
    auto k = kind(target->getReturnType());
    require(dst.empty() ? k == Kind::Void : mode(dst) == k,
            "unsupported call result");
    Call op{dst, identity(target), {}};
    for (unsigned i = 0; i < c->getNumArgs(); ++i) {
      auto *arg = strip(c->getArg(i));
      auto expected = kind(target->getParamDecl(i)->getType());
      if (expected == Kind::Scalar) {
        scalar(arg);
        op.args.emplace_back();
      } else if (isa<DeclRefExpr>(arg)) {
        auto s = ref(arg);
        require(mode(s) == expected, "argument mode mismatch");
        op.args.push_back(s);
      } else if (auto *m = dyn_cast<CXXMemberCallExpr>(arg);
                 m && expected == Kind::Raw) {
        auto temp = fresh("<arg>", Kind::Raw);
        assign(temp, m);
        op.args.push_back(temp);
      } else if (auto *copy = dyn_cast<CXXConstructExpr>(arg);
                 copy && copy->getConstructor()->isCopyConstructor() &&
                 copy->getNumArgs() == 1 && expected == Kind::Shared) {
        op.args.push_back(handle(copy->getArg(0)));
      } else
        throw Unsupported{"unmodeled argument"};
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

  void assign(Slot dst, const Expr *expr) {
    const auto k = mode(dst);
    auto *e = strip(expr);
    if (k == Kind::Scalar) {
      scalar(e);
      return;
    }
    if (isa<CXXNullPtrLiteralExpr>(e)) {
      emit(e, Release{dst});
      return;
    }
    if (auto *ctor = dyn_cast<CXXConstructExpr>(e)) {
      require(owner(k), "unmodeled constructor");
      if (!ctor->getNumArgs()) {
        emit(e, Release{dst});
        return;
      }
      require(ctor->getNumArgs() == 1 &&
                  ctor->getConstructor()->isCopyOrMoveConstructor(),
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
    if (isa<DeclRefExpr>(e)) {
      auto src = ref(e);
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
      require(method && method->getIdentifier() && method->getName() == "get" &&
                  !m->getNumArgs() && k == Kind::Raw,
              "unsupported owner access");
      emit(e, Borrow{dst, handle(m->getImplicitObjectArgument())});
      return;
    }
    if (auto *c = dyn_cast<CallExpr>(e)) {
      auto *fn = c->getDirectCallee();
      if (standard(fn, "move") && c->getNumArgs() == 1) {
        auto src = handle(c->getArg(0));
        require(mode(src) == k && src != dst, "unsupported move");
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
        require(object.isTrivialType(ctx) && !object->isArrayType(),
                "nontrivial factory effects");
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
      emit(e, Destroy{ref(del->getArgument())});
      return;
    }
    if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
      auto *method = m->getMethodDecl();
      require(
          method && method->getIdentifier() && method->getName() == "reset" &&
              (!m->getNumArgs() ||
               (m->getNumArgs() == 1 && isa<CXXDefaultArgExpr>(m->getArg(0)) &&
                mode(handle(m->getImplicitObjectArgument())) == Kind::Unique)),
          "unknown method effects");
      emit(e, Release{handle(m->getImplicitObjectArgument())});
      return;
    }
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(e)) {
      require(op->getOperator() == OO_Equal && op->getNumArgs() == 2,
              "unmodeled operator");
      assign(handle(op->getArg(0)), op->getArg(1));
      return;
    }
    if (auto *c = dyn_cast<CallExpr>(e)) {
      call(c, {});
      return;
    }
    if (auto *b = dyn_cast<BinaryOperator>(e);
        b && b->getOpcode() == BO_Assign &&
        b->getLHS()->getType()->isPointerType()) {
      assign(ref(b->getLHS()), b->getRHS());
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
          if (!nested.contains(site))
            statement(site);
        } else if (auto d = element.getAs<CFGAutomaticObjDtor>()) {
          site = d->getTriggerStmt();
          auto s = slot(d->getVarDecl());
          require(owner(mode(s)), "unmodeled destructor");
          emit(site, Release{s});
        } else if (auto life = element.getAs<CFGLifetimeEnds>()) {
          // Explicit handle contracts can describe otherwise trivial wrappers.
          // Their lifetimes end at scope exit even without a C++ destructor.
          auto *v = life->getVarDecl();
          if (!v->needsDestruction(ctx) && owner(kind(v->getType())))
            emit(life->getTriggerStmt(), Release{slot(v)});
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
          block->condition = handle(m->getImplicitObjectArgument());
        } else if (e->getType()->isPointerType())
          block->condition = ref(e);
        else
          scalar(e);
      }
      for (auto edge : b.succs())
        if (auto *next = edge.getReachableBlock())
          block->successors.push_back(next->getBlockID());
      if (block->successors.size() != 2)
        block->condition.clear();
      else if (invert && !block->condition.empty())
        std::swap(block->successors[0], block->successors[1]);
    } catch (const Unsupported &err) {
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
        require(!method->isVirtual(), "virtual method");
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
                              const Options &options, graph::Facts *facts) {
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
          facts->types.push_back(fields(record, options, absoluteSource));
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
          if (auto state =
                  snapshot(fn, output.back().id, output.back().location))
            facts->snapshots.push_back(std::move(*state));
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
