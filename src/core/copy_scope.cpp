#include "copy_scope.hpp"
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>

namespace lifegraph::core {
namespace {
using namespace clang;

bool shared(const VarDecl *v) {
  if (!v || v->isImplicit() || !v->isLocalVarDecl() || !v->hasLocalStorage() ||
      !v->hasInit() || v->getType()->isReferenceType())
    return false;
  auto *record = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      v->getType().getCanonicalType()->getAsCXXRecordDecl());
  if (!record)
    return false;
  auto *tpl = record->getSpecializedTemplate();
  return tpl->isInStdNamespace() && tpl->getName() == "shared_ptr";
}

// Keep the entry, exit and event blocks. Traverse through empty blocks
// separately for each retained source, stopping at the first event on each
// path. Returning to the source itself is a genuine loop iteration.
void compact(const CFG &cfg, CountModel &model) {
  model.entry = cfg.getEntry().getBlockID();
  model.blocks.try_emplace(model.entry);
  model.blocks.try_emplace(cfg.getExit().getBlockID());
  for (auto *block : cfg) {
    auto keep = model.blocks.find(block->getBlockID());
    if (keep == model.blocks.end() || block == &cfg.getExit())
      continue;
    std::set<BlockId> seen, next;
    std::vector<const CFGBlock *> pending{block};
    while (!pending.empty()) {
      auto *b = pending.back();
      pending.pop_back();
      for (auto edge : b->succs()) {
        auto *dest = edge.getReachableBlock();
        if (!dest || !seen.insert(dest->getBlockID()).second)
          continue;
        if (model.blocks.contains(dest->getBlockID()))
          next.insert(dest->getBlockID());
        else
          pending.push_back(dest);
      }
    }
    // A silent nonterminating suffix must not become a successful exit.
    if (next.empty()) {
      model.reason = "no reachable event or exit after a projected block";
      return;
    }
    keep->second.successors.assign(next.begin(), next.end());
  }
}

// An independent hold would mask a read outside the local's own lifetime.
// Check the local's lexical boundaries before handing counts to the solver.
void checkScope(CountModel &model) {
  std::map<BlockId, bool> incoming{{model.entry, false}};
  std::vector<BlockId> pending{model.entry};
  bool acquired = false, released = false;
  while (!pending.empty()) {
    auto id = pending.back();
    pending.pop_back();
    auto live = incoming.at(id);
    const auto &block = model.blocks.at(id);
    for (auto &event : block.events) {
      if ((event.kind == "acquire") == live) {
        model.reason = "inconsistent copy lifetime at " + event.location;
        return;
      }
      if (event.kind == "acquire")
        acquired = live = true;
      if (event.kind == "release") {
        released = true;
        live = false;
      }
    }
    if (block.successors.empty() && live) {
      model.reason = "exit without automatic cleanup of selected copy";
      return;
    }
    for (auto dst : block.successors) {
      auto [it, fresh] = incoming.emplace(dst, live);
      if (fresh)
        pending.push_back(dst);
      else if (it->second != live) {
        model.reason = "conflicting copy lifetime at CFG join";
        return;
      }
    }
  }
  if (!acquired || !released)
    model.reason = "selected copy or its cleanup is unreachable";
}

void project(const FunctionDecl *fn, const VarDecl *var, CountModel &model) {
  auto &ctx = fn->getASTContext();
  auto &sm = ctx.getSourceManager();
  CFG::BuildOptions opts;
  opts.AddImplicitDtors = true;
  opts.AddTemporaryDtors = true;
  opts.setAlwaysAdd(Stmt::DeclRefExprClass);
  opts.setAlwaysAdd(Stmt::DeclStmtClass);
  auto cfg = CFG::buildCFG(fn, fn->getBody(), &ctx, opts);
  if (!cfg) {
    model.reason = "CFG construction failed";
    return;
  }
  unsigned declarations = 0;
  std::set<const DeclRefExpr *> uses;
  for (auto *block : *cfg) {
    const auto id = block->getBlockID();
    unsigned index = 0;
    for (auto element : *block) {
      ++index;
      if (auto item = element.getAs<CFGStmt>()) {
        auto *s = item->getStmt();
        if (auto *d = dyn_cast<DeclStmt>(s);
            d && d->isSingleDecl() && d->getSingleDecl() == var) {
          ++declarations;
          model.blocks[id].events.push_back({"acquire", model.location});
        } else if (auto *ref = dyn_cast<DeclRefExpr>(s);
                   ref && ref->getDecl() == var) {
          auto loc = sm.getExpansionLoc(ref->getLocation());
          if (!loc.isValid() || !uses.insert(ref).second) {
            model.reason = "ambiguous CFG use of selected copy";
            return;
          }
          model.blocks[id].events.push_back({"use", loc.printToString(sm)});
        }
      } else if (auto dtor = element.getAs<CFGAutomaticObjDtor>();
                 dtor && dtor->getVarDecl() == var) {
        auto suffix =
            "@cleanup:" + std::to_string(id) + ":" + std::to_string(index);
        model.blocks[id].events.push_back({"release", model.location + suffix});
      }
    }
  }
  if (declarations != 1) {
    model.reason = "missing or ambiguous CFG declaration of selected copy";
    return;
  }
  compact(*cfg, model);
  if (model.reason.empty())
    checkScope(model);
}
} // namespace

std::optional<CountModel> copyScope(const FunctionDecl *fn,
                                    const std::string &id,
                                    const std::string &absoluteSource,
                                    unsigned line) {
  auto &sm = fn->getASTContext().getSourceManager();
  const VarDecl *selected = nullptr;
  CountModel model;
  // Function-scope DeclContext includes automatic variables in nested
  // compounds. Match the actual declaration, never an identifier spelling.
  for (auto *d : fn->decls()) {
    auto *v = dyn_cast<VarDecl>(d);
    if (!shared(v))
      continue;
    auto loc = sm.getExpansionLoc(v->getLocation());
    if (loc.isInvalid() || !sm.isWrittenInMainFile(loc) ||
        sm.getSpellingLineNumber(loc) != line)
      continue;
    if (selected) {
      model.reason = "multiple automatic shared handles on selected line";
      return model;
    }
    selected = v;
    model.id = id;
    model.name = fn->getQualifiedNameAsString();
    model.location = loc.printToString(sm);
    model.resource = v->getNameAsString();
    model.mode = "stable_copy";
    model.holds = 1;
  }
  if (!selected)
    return std::nullopt;
  if (selected->getLocation().isMacroID() ||
      !model.location.starts_with(absoluteSource + ":" + std::to_string(line) +
                                  ":"))
    model.reason = "macro or remapped copy declaration";
  else
    project(fn, selected, model);
  if (!model.reason.empty())
    model.blocks.clear();
  return model;
}
} // namespace lifegraph::core
