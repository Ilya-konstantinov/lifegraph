#include "lowering.hpp"
#include <unordered_set>

namespace lifegraph::core::lowering {

namespace {
const BinaryOperator *logical(const Stmt *s) {
  auto *b = dyn_cast_or_null<BinaryOperator>(s);
  return b && b->isLogicalOp() ? b : nullptr;
}

const Expr *lastExpr(const CFGBlock &b) {
  if (b.empty())
    return nullptr;
  auto stmt = b.back().getAs<CFGStmt>();
  return stmt ? dyn_cast<Expr>(stmt->getStmt()) : nullptr;
}

// Clang materializes !(a && b) in a join containing the logical expression
// and its negation. Neither is a new evaluation. Only bypass this precise
// shape, never a block containing cleanup, a store, or another expression.
struct Join {
  const Expr *result;
  const BinaryOperator *value;
  bool inverted;
};
Join negation(const CFGBlock *b) {
  if (!b || b->size() != 2 || (b->succ_size() != 1 && b->succ_size() != 2))
    return {};
  auto *term = b->getTerminatorStmt();
  if (term && !logical(term) && !isa<IfStmt, WhileStmt, DoStmt, ForStmt>(term))
    return {};
  auto first = b->front().getAs<CFGStmt>();
  auto *value = first ? logical(first->getStmt()) : nullptr;
  auto *result = lastExpr(*b);
  if (!value || !result)
    return {};
  auto *e = strip(result);
  bool inverted = false;
  while (auto *u = dyn_cast<UnaryOperator>(e)) {
    if (u->getOpcode() != UO_LNot)
      return {};
    inverted = !inverted;
    e = strip(u->getSubExpr());
  }
  if (e != value || result == value)
    return {};
  return {result, value, inverted};
}

// An edge into a join carries the value of the last operand evaluated.
// The left operand can finish && only when false, and || only when true.
bool finishes(const Expr *tree, const Expr *operand, bool truth) {
  tree = strip(tree);
  if (tree == strip(operand))
    return true;
  auto *b = logical(tree);
  return b && (finishes(b->getRHS(), operand, truth) ||
               (truth == (b->getOpcode() == BO_LOr) &&
                finishes(b->getLHS(), operand, truth)));
}

const CFGBlock *route(const CFGBlock *next, const Expr *operand, bool truth) {
  for (;;) {
    auto join = negation(next);
    if (!join.value || !finishes(join.value, operand, truth))
      return next;
    truth ^= join.inverted;
    operand = join.result;
    auto edge = next->succ_begin();
    if (next->succ_size() == 2 && !truth)
      ++edge;
    next = edge->getReachableBlock();
  }
}
} // namespace

void Lowering::lowerBlock(const CFGBlock &b) {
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
    else if (auto init = element.getAs<CFGInitializer>()) {
      auto *expr = init->getInitializer()->getInit();
      nested.insert(expr);
      mark(mark, expr);
    }
  auto *term = b.getTerminatorStmt();
  auto *cond = dyn_cast_or_null<Expr>(b.getTerminatorCondition(false));
  // Only the last leaf belongs to this CFG block. In particular the
  // terminator of the last block may still name the whole expression.
  if (cond && logical(strip(cond)) && !isa<SwitchStmt>(term))
    if (auto *leaf = b.getLastCondition())
      cond = leaf;
  bool split = !term && b.succ_size() == 1 &&
               negation(b.succ_begin()->getReachableBlock()).value;
  if (split)
    cond = lastExpr(b);
  if (cond) {
    nested.insert(cond);
    mark(mark, cond);
  }
  const Stmt *site = nullptr;
  try {
    require(!split || cond, "unresolved short-circuit operand");
    require(!negation(&b).value, "unresolved logical join");
    for (auto element : b) {
      if (auto item = element.getAs<CFGStmt>()) {
        site = item->getStmt();
        if (!nested.contains(site)) {
          statement(site);
          cleanup(site);
        }
      } else
        lifetime(element, site);
    }
    site = term;
    require(!term || logical(term) ||
                isa<IfStmt, WhileStmt, DoStmt, ForStmt, BreakStmt, ContinueStmt,
                    SwitchStmt>(term),
            "unmodeled control flow");
    bool invert = false;
    if (isa_and_nonnull<SwitchStmt>(term)) {
      require(cond && kind(cond->getType()) == Kind::Scalar,
              "unsupported switch");
      scalar(cond); // case order is unrelated to pointer truth
    } else
      invert = condition(cond);
    if (logical(term) || split)
      for (const auto &s : temporaries)
        require(!owner(mode(s)), "owner temporary spans logical operands");
    if (!temporaries.empty()) {
      if (!block->condition.empty() && mode(block->condition) != Kind::Scalar) {
        auto truth = fresh("<condition>", Kind::Raw);
        emit(term, Borrow{truth, block->condition});
        block->condition = truth;
      }
      cleanup(term);
    }
    bool truth = true;
    for (auto edge : b.succs()) {
      const auto *next = edge.getReachableBlock();
      if (split) {
        for (bool result : {true, false}) {
          auto *dest = route(next, cond, result);
          require(dest != next, "ambiguous logical join");
          if (dest)
            block->successors.push_back(dest->getBlockID());
        }
      } else {
        if (cond && b.succ_size() == 2 && !isa<SwitchStmt>(term))
          next = route(next, cond, truth);
        if (next)
          block->successors.push_back(next->getBlockID());
      }
      truth = false;
    }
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

} // namespace lifegraph::core::lowering
