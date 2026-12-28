#include "copy_audit.hpp"
#include "range_copy.hpp"
#include "type_observations.hpp"
#include <algorithm>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Lex/Lexer.h>
#include <llvm/Support/Path.h>

namespace lifegraph::core {
namespace {
using namespace clang;

const Expr *strip(const Expr *e) {
  while (e) {
    e = e->IgnoreParenImpCasts();
    if (auto *x = dyn_cast<ExprWithCleanups>(e))
      e = x->getSubExpr();
    else if (auto *x = dyn_cast<MaterializeTemporaryExpr>(e))
      e = x->getSubExpr();
    else if (auto *x = dyn_cast<CXXBindTemporaryExpr>(e))
      e = x->getSubExpr();
    else
      break;
  }
  return e;
}

std::string location(const FunctionDecl *fn, SourceLocation loc) {
  auto &sm = fn->getASTContext().getSourceManager();
  return sm.getExpansionLoc(loc).printToString(sm);
}
std::string text(const FunctionDecl *fn, const Expr *e) {
  auto &ctx = fn->getASTContext();
  return Lexer::getSourceText(
             CharSourceRange::getTokenRange(e->getSourceRange()),
             ctx.getSourceManager(), ctx.getLangOpts())
      .str();
}
// A review diff can replace precisely one stand-alone declaration. Never
// synthesize source from a macro expansion or from pretty-printed types.
graph::DeclarationRange declaration(const VarDecl *v, const DeclStmt *d,
                                    const Expr *rhs) {
  auto &ctx = v->getASTContext();
  auto &sm = ctx.getSourceManager();
  auto b = d->getBeginLoc(), e = d->getEndLoc();
  if (!d->isSingleDecl() || v->hasAttrs() || v->isConstexpr() ||
      v->getInitStyle() != VarDecl::CInit || v->getStorageClass() != SC_None ||
      !b.isFileID() || !e.isFileID() || !v->getLocation().isFileID() ||
      !rhs->getBeginLoc().isFileID() || !rhs->getEndLoc().isFileID() ||
      !sm.isWrittenInSameFile(b, e) ||
      sm.getSpellingLineNumber(b) != sm.getSpellingLineNumber(e))
    return {};
  auto file = sm.getFileEntryRefForID(sm.getFileID(b));
  if (!file)
    return {};
  auto name = file->getFileEntry().tryGetRealPathName();
  if (name.empty())
    name = sm.getFilename(b);
  if (!llvm::sys::path::is_absolute(name))
    return {};
  auto begin = sm.getFileOffset(b), end = sm.getFileOffset(e);
  auto buf = sm.getBufferData(sm.getFileID(b));
  if (end >= buf.size() || buf[end] != ';' || begin >= end)
    return {};
  auto prefix = buf.take_front(begin);
  auto newline = prefix.rfind('\n');
  if (!prefix.substr(newline == llvm::StringRef::npos ? 0 : newline + 1)
           .trim()
           .empty())
    return {};
  auto body = buf.slice(begin, end);
  if (body.contains("/*") || body.contains("//") || body.contains('\\') ||
      !body.contains('=') ||
      body.split('=').second.trim() !=
          Lexer::getSourceText(
              CharSourceRange::getTokenRange(rhs->getSourceRange()), sm,
              ctx.getLangOpts()))
    return {};
  return {name.str(), begin, end + 1};
}

// An argument escaping a local scope is normally blocked. For a direct
// call, preserve enough information to try a stronger check in the linked
// program. Restrict rewrites to literal "name.get()" spelled in this file.
graph::DeclarationRange getArgument(const CallExpr *call,
                                    const DeclRefExpr *ref, const VarDecl *var,
                                    const graph::CopySite &site) {
  auto *target = call->getDirectCallee();
  if (!target || isa<CXXMethodDecl>(target) || target->isVariadic() ||
      target->getNumParams() != 1 || call->getNumArgs() != 1 ||
      !target->getParamDecl(0)->getType()->isPointerType() ||
      site.edit.file.empty() || !site.sameHandle || !site.declaration ||
      call->getBeginLoc().isMacroID())
    return {};
  auto *get = dyn_cast<CXXMemberCallExpr>(strip(call->getArg(0)));
  auto *method = get ? get->getMethodDecl() : nullptr;
  if (!method || !method->getIdentifier() || method->getName() != "get" ||
      get->getNumArgs() || strip(get->getImplicitObjectArgument()) != ref)
    return {};
  auto &ctx = var->getASTContext();
  auto &sm = ctx.getSourceManager();
  auto first = get->getBeginLoc(), last = get->getEndLoc();
  if (!first.isFileID() || !last.isFileID() || !ref->getLocation().isFileID() ||
      !sm.isWrittenInSameFile(var->getLocation(), first) ||
      !sm.isWrittenInSameFile(first, last))
    return {};
  auto token = Lexer::getSourceText(
      CharSourceRange::getTokenRange(get->getSourceRange()), sm,
      ctx.getLangOpts());
  if (token != site.variable + ".get()")
    return {};
  auto start = sm.getFileOffset(first);
  return {site.edit.file, start, start + static_cast<unsigned>(token.size())};
}

bool standard(const FunctionDecl *fn, llvm::StringRef name) {
  return fn && fn->isInStdNamespace() && fn->getIdentifier() &&
         fn->getName() == name;
}
bool move(const FunctionDecl *fn) {
  return standard(fn, "move") || standard(fn, "forward");
}
bool pointerCast(const FunctionDecl *fn) {
  return standard(fn, "dynamic_pointer_cast") ||
         standard(fn, "static_pointer_cast") ||
         standard(fn, "const_pointer_cast") ||
         standard(fn, "reinterpret_pointer_cast");
}
const Expr *collection(const Expr *e) {
  if (auto *a = dyn_cast<ArraySubscriptExpr>(e))
    return strip(a->getBase());
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
      op && op->getOperator() == OO_Subscript)
    return strip(op->getArg(0));
  if (auto *m = dyn_cast<CXXMemberCallExpr>(e)) {
    auto *fn = m->getMethodDecl();
    if (fn && fn->getIdentifier() &&
        (fn->getName() == "at" || fn->getName() == "front" ||
         fn->getName() == "back"))
      return strip(m->getImplicitObjectArgument());
  }
  return nullptr;
}

// Compare declaration identities, never names. Forget indices so writes
// through another index conservatively overlap the selected element.
using Keys = std::vector<const ValueDecl *>;
bool keys(const Expr *e, Keys &out, unsigned depth = 0) {
  e = strip(e);
  if (!e || depth > 32)
    return false;
  if (auto *v = dyn_cast<DeclRefExpr>(e)) {
    // A named lvalue reference denotes the original slot, including when
    // someone binds a second name to a vector element before this copy.
    if (auto *alias = dyn_cast<VarDecl>(v->getDecl());
        alias && !isa<ParmVarDecl>(alias) && alias->hasLocalStorage() &&
        alias->getType()->isLValueReferenceType() && alias->hasInit())
      return keys(alias->getInit(), out, depth + 1);
    out.push_back(v->getDecl());
    return true;
  }
  if (isa<CXXThisExpr>(e))
    return true;
  if (auto *m = dyn_cast<MemberExpr>(e)) {
    if (!keys(m->getBase(), out, depth + 1))
      return false;
    out.push_back(m->getMemberDecl());
    return true;
  }
  if (auto *base = collection(e))
    return keys(base, out, depth + 1);
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(e);
      op && (op->getOperator() == OO_Arrow || op->getOperator() == OO_Star))
    return keys(op->getArg(0), out, depth + 1);
  if (auto *u = dyn_cast<UnaryOperator>(e);
      u && (u->getOpcode() == UO_Deref || u->getOpcode() == UO_AddrOf))
    return keys(u->getSubExpr(), out, depth + 1);
  return false;
}
bool overlap(const Expr *a, const Expr *b) {
  Keys x, y;
  if (!keys(a, x) || !keys(b, y) || x.empty() || y.empty())
    return false;
  auto n = std::min(x.size(), y.size());
  return std::equal(x.begin(), x.begin() + n, y.begin());
}
bool readonly(QualType t) {
  return t->isReferenceType() || t->isPointerType()
             ? t->getPointeeType().isConstQualified()
             : t->isArithmeticType() || t->isEnumeralType();
}
} // namespace

void CopyScan::begin(const FunctionDecl *f, std::string key) {
  fn = f;
  id = std::move(key);
  typeUses.reset();
  active.clear();
  scopes.clear();
}

bool CopyScan::observesType(const VarDecl *var) {
  if (!typeUses)
    typeUses = typeObservations(fn);
  return typeUses->contains(var);
}

void CopyScan::candidate(const VarDecl *var, const Expr *init,
                         const Stmt *start, const Path &path) {
  if (!init || !scopes.contains(var))
    return;
  auto *scope = scopes.at(var);
  auto *src = strip(init);
  std::string origin;
  bool moved = false;
  if (auto *c = dyn_cast<CXXConstructExpr>(src)) {
    if (!c->getNumArgs() || !sharedHandle(c->getArg(0)->getType(), options))
      return;
    if (c->getNumArgs() != 1)
      return; // aliasing constructor, not a local handle copy
    moved = c->getConstructor()->isMoveConstructor();
    src = strip(c->getArg(0));
  }
  if (auto *c = dyn_cast<CallExpr>(src); c && c->getNumArgs() == 1) {
    auto *target = c->getDirectCallee();
    if (pointerCast(target)) {
      origin = target->getNameAsString();
      src = strip(c->getArg(0));
    }
  }
  if (auto *call = dyn_cast<CallExpr>(src);
      call && move(call->getDirectCallee())) {
    moved = true;
    src = strip(call->getArg(0));
  }
  if (!sharedHandle(src->getType(), options))
    return;
  auto *anchor = src;
  if (auto *loop = dyn_cast<CXXForRangeStmt>(scope);
      loop && loop->getLoopVariable() == var) {
    origin = "range";
    anchor = strip(loop->getRangeInit());
  } else if (auto *base = collection(src)) {
    anchor = base;
    if (origin.empty())
      origin = "element";
  } else if (origin.empty()) {
    if (!src->isLValue() && !moved)
      return; // factory result
    origin = isa<MemberExpr>(src) ? "member" : "handle";
  }
  bool assignment = isa<CXXOperatorCallExpr>(start);
  auto loc =
      location(fn, assignment ? start->getBeginLoc() : var->getLocation());
  auto &site = facts.sites[{id, loc}];
  site.name = fn->getQualifiedNameAsString();
  site.variable = var->getNameAsString();
  site.origin = origin;
  site.source = text(fn, origin == "range" ? anchor : strip(init));
  auto &ctx = fn->getASTContext();
  auto *record = var->getType()->getAsCXXRecordDecl();
  site.sameHandle =
      record && record->isInStdNamespace() &&
      ctx.hasSameUnqualifiedType(var->getType(), src->getType()) &&
      src->isLValue();
  site.declaration = !assignment && isa<CompoundStmt>(scope) &&
                     !origin.ends_with("_pointer_cast");
  if (site.sameHandle && site.declaration && !moved)
    site.edit = declaration(var, cast<DeclStmt>(start), src);
  if (origin == "range" && !moved) {
    auto *loop = cast<CXXForRangeStmt>(scope);
    site.edit = rangeDeclaration(var, loop, anchor, src);
    if (!site.sameHandle) {
      site.assumptions.insert("review_pointee_qualification_and_overloads");
      if (site.edit.file.empty())
        site.blockers.insert("converting_range_element");
    }
  }
  if (!record || !record->isInStdNamespace())
    site.assumptions.insert("check_custom_handle_semantics");
  site.assumptions.insert("owner_remains_live_and_unchanged");
  site.assumptions.insert("no_hidden_alias_or_count_observation");
  if (origin == "range" || collection(src))
    site.assumptions.insert("stable_element_and_collection");
  if (origin.ends_with("_pointer_cast"))
    site.assumptions.insert("preserve_cast_and_null_semantics");
  if (assignment) {
    site.assumptions.insert("check_assignment_and_prior_value");
    auto *ctor = dyn_cast_or_null<CXXConstructExpr>(strip(var->getInit()));
    if (path.empty() || path.back() != scope || !ctor ||
        !ctor->getConstructor()->isDefaultConstructor())
      site.hazards.insert("prior_value_or_conditional_assignment");
  }
  if (auto *decl = dyn_cast<DeclStmt>(start); decl && !decl->isSingleDecl())
    site.hazards.insert("multiple_declarators");
  if (observesType(var))
    site.blockers.insert("handle_type_observed");
  if (moved)
    site.blockers.insert("move_source");
  Keys k;
  if (!keys(anchor, k) || k.empty() || !src->isLValue())
    site.hazards.insert("unstable_source");
  if (var->getType().isVolatileQualified())
    site.blockers.insert("volatile");
  active.push_back({var, scope, start, anchor, &site});
}

void CopyScan::use(const DeclRefExpr *ref, const Path &path, Local &local) {
  auto &site = *local.site;
  auto mark = [&](const std::string &kind, bool ok = false) {
    site.uses.emplace(location(fn, ref->getLocation()), kind);
    if (ok)
      site.observes = true;
    else
      site.blockers.insert(kind);
  };
  if (site.origin == "range" && !site.sameHandle &&
      !vectorSizeRead(path, local.scope))
    return mark("pointee_qualification_change");
  for (auto it = path.rbegin(); it != path.rend() && *it != local.scope; ++it) {
    if (isa<LambdaExpr, BlockExpr>(*it))
      return mark("capture");
    if (isa<UnaryExprOrTypeTraitExpr>(*it)) {
      site.uses.emplace(location(fn, ref->getLocation()), "unevaluated");
      return;
    }
  }
  bool pointee = false, raw = false, field = false;
  const Stmt *child = ref;
  for (auto it = path.rbegin(); it != path.rend(); child = *it++) {
    auto *s = *it;
    if (auto *cast = dyn_cast<ImplicitCastExpr>(s)) {
      if (pointee && (cast->getCastKind() == CK_PointerToBoolean ||
                      (cast->getCastKind() == CK_LValueToRValue &&
                       (cast->getType()->isArithmeticType() ||
                        cast->getType()->isEnumeralType()))))
        return mark(raw ? "get_read" : "read", true);
      continue;
    }
    if (isa<ParenExpr, ExprWithCleanups, MaterializeTemporaryExpr,
            CXXBindTemporaryExpr>(s))
      continue;
    if (auto *m = dyn_cast<MemberExpr>(s)) {
      if (isa<CXXMethodDecl>(m->getMemberDecl()))
        continue;
      if (!pointee)
        break;
      field = true;
      continue;
    }
    if (pointee && isa<ArraySubscriptExpr>(s) &&
        cast<ArraySubscriptExpr>(s)->getBase() == child)
      continue;
    if (auto *u = dyn_cast<UnaryOperator>(s);
        u && pointee && u->getOpcode() == UO_Deref)
      continue;
    if (auto *b = dyn_cast<BinaryOperator>(s); b && b->isEqualityOp() && raw)
      return mark("get_compare", true);
    if (auto *c = dyn_cast<CXXConstructExpr>(s);
        c && field && c->getConstructor()->getParent()->isInStdNamespace() &&
        c->getConstructor()->getParent()->getName() == "basic_string")
      return mark("field_string_copy", true);
    auto *call = dyn_cast<CallExpr>(s);
    if (!call)
      break;
    auto *target = call->getDirectCallee();
    if (!target)
      return mark("indirect_argument");
    if (move(target))
      return mark("move");
    if (auto *op = dyn_cast<CXXOperatorCallExpr>(s)) {
      if ((op->getOperator() == OO_Arrow || op->getOperator() == OO_Star) &&
          op->getNumArgs() == 1) {
        pointee = true;
        continue;
      }
      if (!pointee &&
          (op->getOperator() == OO_EqualEqual ||
           op->getOperator() == OO_ExclaimEqual) &&
          target->isInStdNamespace())
        return mark("compare", true);
      if (op->getOperator() == OO_Equal && op->getArg(0) == child)
        return mark("reassignment");
    }
    if (auto *member = dyn_cast<CXXMemberCallExpr>(call);
        member && member->getCallee() == child) {
      auto *method = member->getMethodDecl();
      if (!method || method->isVirtual())
        return mark("virtual_call");
      if (isa<CXXConversionDecl>(method) &&
          method->getReturnType()->isBooleanType())
        return mark("null_check", true);
      if (!pointee) {
        if (method->getIdentifier() && method->getName() == "get" &&
            method->isConst() && method->getReturnType()->isPointerType()) {
          raw = pointee = true;
          continue;
        }
        if (method->getIdentifier() &&
            (method->getName() == "use_count" || method->getName() == "unique"))
          return mark("owner_count");
        return mark("handle_operation");
      }
      if (method->isConst() && method->getReturnType()->isArithmeticType()) {
        site.assumptions.insert("check_receiver_effects");
        return mark("const_method", true);
      }
      return mark("receiver_effect");
    }
    if (auto *m = dyn_cast<CXXMemberCallExpr>(call);
        m && !pointee && target->getIdentifier() &&
        target->getName() == "push_back" && target->getNumParams() == 1 &&
        call->getNumArgs() == 1 && call->getArg(0) == child &&
        m->getMethodDecl()) {
      auto *record = m->getMethodDecl()->getParent();
      auto t = target->getParamDecl(0)->getType();
      if (record->isInStdNamespace() && record->getIdentifier() &&
          (record->getName() == "vector" || record->getName() == "deque" ||
           record->getName() == "list") &&
          t->isLValueReferenceType() &&
          t.getNonReferenceType().isConstQualified() &&
          fn->getASTContext().hasSameUnqualifiedType(t.getNonReferenceType(),
                                                     local.variable->getType()))
        return mark("container_owner_copy");
    }
    if (standard(target, "find") && !pointee) {
      site.assumptions.insert("preserve_handle_comparisons");
      return mark("handle_comparison");
    }
    if (raw)
      if (auto range = getArgument(call, ref, local.variable, site);
          !range.file.empty())
        site.getArguments.emplace(location(fn, ref->getLocation()),
                                  std::move(range));
    return mark(raw       ? "get_escape"
                : pointee ? "pointee_escape"
                          : "owner_argument");
  }
  mark(raw       ? "get_escape"
       : pointee ? "pointee_escape_or_write"
                 : "handle_escape");
}

void CopyScan::effect(const Stmt *s, Local &local) {
  auto &site = *local.site;
  auto record = [&](const std::string &kind, bool block = true) {
    site.effects.emplace(location(fn, s->getBeginLoc()), kind);
    if (block)
      site.hazards.insert(kind);
    else
      site.assumptions.insert(kind);
  };
  auto touches = [&](const Expr *e) { return overlap(e, local.anchor); };
  if (auto *b = dyn_cast<BinaryOperator>(s);
      b && b->isAssignmentOp() && touches(b->getLHS()))
    return record("source_write");
  if (auto *u = dyn_cast<UnaryOperator>(s);
      u && u->isIncrementDecrementOp() && touches(u->getSubExpr()))
    return record("source_write");
  if (isa<CoroutineBodyStmt, CoawaitExpr, CoyieldExpr, GCCAsmStmt, MSAsmStmt>(
          s))
    return record("unsupported_effect");
  if (auto *d = dyn_cast<CXXDeleteExpr>(s); d && touches(d->getArgument()))
    return record("source_delete");
  auto *call = dyn_cast<CallExpr>(s);
  if (!call)
    return;
  auto *target = call->getDirectCallee();
  auto *method = dyn_cast_or_null<CXXMethodDecl>(target);
  if (!target || (method && method->isVirtual()))
    return record("indirect_or_virtual_effect");
  if (auto *m = dyn_cast<CXXMemberCallExpr>(call)) {
    if (method && method->getIdentifier() &&
        (method->getName() == "use_count" || method->getName() == "unique" ||
         (method->getParent()->isInStdNamespace() &&
          (method->getName() == "expired" ||
           (method->getName() == "lock" &&
            sharedHandle(method->getReturnType(), options))))))
      return record("owner_count_observed");
    if ((!method || !method->isConst()) &&
        touches(m->getImplicitObjectArgument()))
      return record("source_mutation");
  }
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(call)) {
    if (op->getOperator() == OO_Call)
      return record("callback_effect");
    if (op->isAssignmentOp() && touches(op->getArg(0)))
      return record("source_write");
    if (op->getOperator() == OO_Arrow || op->getOperator() == OO_Star ||
        op->getOperator() == OO_Subscript)
      return;
  }
  if (move(target) && call->getNumArgs() && touches(call->getArg(0)))
    return record("source_move");
  for (unsigned i = 0; i < call->getNumArgs(); ++i)
    if (touches(call->getArg(i)) &&
        (i >= target->getNumParams() ||
         !readonly(target->getParamDecl(i)->getType())))
      return record("source_argument");
  if (target->isInStdNamespace() ||
      (method && method->getParent()->isInStdNamespace()))
    return;
  if (method && method->isConst())
    return record("check_const_method_effects", false);
  if (target->getNumParams() && !method && !target->isVariadic() &&
      std::all_of(target->param_begin(), target->param_end(),
                  [](auto *p) { return readonly(p->getType()); }))
    return record("check_readonly_call_effects", false);
  record("unknown_call_effect");
}

void CopyScan::enter(const Stmt *s, const Path &path) {
  if (!fn || id.empty())
    return;
  if (auto *decl = dyn_cast<DeclStmt>(s); decl && !path.empty()) {
    for (auto *d : decl->decls()) {
      auto *v = dyn_cast<VarDecl>(d);
      if (!v || v->isImplicit() || !v->hasLocalStorage() ||
          v->getType()->isReferenceType() ||
          !sharedHandle(v->getType(), options))
        continue;
      scopes[v] = path.back();
      candidate(v, v->getInit(), s, path);
    }
  }
  if (auto *op = dyn_cast<CXXOperatorCallExpr>(s);
      op && op->getOperator() == OO_Equal && op->getNumArgs() == 2) {
    if (auto *r = dyn_cast<DeclRefExpr>(strip(op->getArg(0))))
      if (auto *v = dyn_cast<VarDecl>(r->getDecl()); v && scopes.contains(v))
        candidate(v, op->getArg(1), s, path);
  }
  for (auto &local : active) {
    if (s == local.start ||
        std::find(path.begin(), path.end(), local.start) != path.end()) {
      if (s->getBeginLoc().isMacroID() || s->getEndLoc().isMacroID())
        local.site->edit = {};
      continue;
    }
    if (auto *r = dyn_cast<DeclRefExpr>(s); r && r->getDecl() == local.variable)
      use(r, path, local);
    effect(s, local);
  }
}

void CopyScan::leave(const Stmt *s) {
  std::erase_if(active, [s](auto &v) { return v.scope == s; });
}
} // namespace lifegraph::core
