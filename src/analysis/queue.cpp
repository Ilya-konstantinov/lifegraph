#include "lifegraph/analysis/queue.hpp"
#include "lifegraph/frontend/clang.hpp"
#include <map>
#include <utility>

namespace lifegraph::analysis {
namespace {
// Restrict the receiver to a direct field of this instance.
std::string receiver(CXCursor call, CXCursor root) {
  if (call.kind != CXCursor_CallExpr)
    return {};
  auto args = children(call);
  if (args.empty() || args[0].kind != CXCursor_MemberRefExpr)
    return {};
  auto object = children(args[0]);
  if (object.size() != 1 || object[0].kind != CXCursor_MemberRefExpr)
    return {};
  auto field = clang_getCursorReferenced(object[0]);
  if (field.kind != CXCursor_FieldDecl ||
      !clang_equalCursors(clang_getCursorSemanticParent(field), root))
    return {};
  for (auto base : children(object[0]))
    if (base.kind != CXCursor_CXXThisExpr)
      return {};
  return name(field);
}

// Only direct init-captures [r = renderer] or [r = this->renderer].
// Token inspection distinguishes by-value capture from [this], [&r = ...]
// and captures of a raw pointer via .get().
std::set<std::string> captures(CXCursor lambda,
                               const std::set<std::string> &fields) {
  auto tu = clang_Cursor_getTranslationUnit(lambda);
  CXToken *tokens = nullptr;
  unsigned n = 0;
  clang_tokenize(tu, clang_getCursorExtent(lambda), &tokens, &n);
  std::set<std::string> result;
  std::vector<std::string> part;
  for (unsigned i = 1; i < n; ++i) {
    auto t = str(clang_getTokenSpelling(tu, tokens[i]));
    if (t != "," && t != "]") {
      part.push_back(t);
      continue;
    }
    if ((part.size() == 3 ||
         (part.size() == 5 && part[2] == "this" && part[3] == "->")) &&
        part[1] == "=" && fields.contains(part.back())) {
      auto field =
          clang_getCursor(tu, clang_getTokenLocation(tu, tokens[i - 1]));
      if (clang_getCursorReferenced(field).kind == CXCursor_FieldDecl)
        result.insert(part.back());
    }
    if (t == "]")
      break;
    part.clear();
  }
  clang_disposeTokens(tu, tokens, n);
  return result;
}

// The whole destructor must reduce to a straight-line sequence of calls.
// Reject even a partial match if a later statement is not modelled. The
// budgets also bound repeated inlining in a diamond-shaped call graph.
struct Shutdown {
  CXCursor root;
  std::map<std::string, std::string> states;
  std::set<std::string> active;
  unsigned budget = 512;

  bool step(CXCursor call) {
    if (call.kind != CXCursor_CallExpr || budget == 0)
      return false;
    --budget;
    auto target = clang_getCursorReferenced(call);
    if (target.kind != CXCursor_CXXMethod ||
        clang_CXXMethod_isVirtual(target) || clang_CXXMethod_isStatic(target))
      return false;
    auto q = receiver(call, root);
    auto argc = clang_Cursor_getNumArguments(call);
    if (!q.empty()) {
      auto op = name(call);
      if (op == "stop" && argc == 0)
        states[q] = "stop";
      else if (op == "join_for" && argc == 1 &&
               clang_Cursor_getArgument(call, 0).kind ==
                   CXCursor_IntegerLiteral)
        states[q] = "timeout";
      else if (op == "join" && argc == 0 && states[q] == "stop")
        states[q] = "join";
      else
        return false;
      return true;
    }

    // Calls on another Engine instance must never discharge this one's
    // obligations.
    if (argc != 0 ||
        !clang_equalCursors(clang_getCursorSemanticParent(target), root))
      return false;
    auto callee = children(call);
    if (callee.size() != 1 || callee.front().kind != CXCursor_MemberRefExpr)
      return false;
    for (auto object : children(callee.front()))
      if (object.kind != CXCursor_CXXThisExpr)
        return false;
    return walk(target);
  }

  bool walk(CXCursor method) {
    auto definition = clang_getCursorDefinition(method);
    if (clang_Cursor_isNull(definition) || active.size() >= 32)
      return false;
    auto usr = id(definition);
    if (usr.empty() || !active.insert(usr).second)
      return false;
    for (auto body : children(definition)) {
      if (body.kind != CXCursor_CompoundStmt)
        continue;
      for (auto stmt : children(body))
        if (!step(stmt))
          return false;
      active.erase(usr);
      return true;
    }
    return false;
  }
};

} // namespace
QueueReport queues(CXCursor root, const std::set<std::string> &fields) {
  std::map<std::string, std::string> states;
  std::vector<CXCursor> methods;
  for (auto c : children(root)) {
    if (c.kind == CXCursor_CXXMethod || c.kind == CXCursor_Constructor)
      methods.push_back(clang_getCursorDefinition(c));
    if (c.kind != CXCursor_Destructor)
      continue;
    Shutdown shutdown{root, {}, {}};
    if (shutdown.walk(c))
      states = std::move(shutdown.states);
  }

  QueueReport result;
  if (fields.empty())
    return result;
  for (auto method : methods) {
    if (clang_Cursor_isNull(method))
      continue;
    for (auto call : descendants(method)) {
      if (call.kind != CXCursor_CallExpr || name(call) != "submit")
        continue;
      auto q = receiver(call, root);
      if (q.empty() || clang_Cursor_getNumArguments(call) != 1)
        continue;
      auto arg = clang_Cursor_getArgument(call, 0);
      auto nodes = descendants(arg);
      nodes.push_back(arg);
      for (auto node : nodes) {
        if (node.kind != CXCursor_LambdaExpr)
          continue;
        for (const auto &f : captures(node, fields)) {
          unsigned line = 0;
          clang_getExpansionLocation(clang_getCursorLocation(node), nullptr,
                                     &line, nullptr, nullptr);
          auto where = q + ".submit (line " + std::to_string(line) +
                       "), captures " + f + ". ";
          auto pipeline = q + ".stop() → " + q + ".join() → destroy " + f;
          result.allJoined &= states[q] == "join";
          if (states[q] == "join")
            result.lines.push_back(
                "[JOIN] " + where + pipeline +
                ". Borrowing requires stop to reject new tasks, join to wait "
                "for every task, "
                "neither operation to throw, a stable owner until completion, "
                "and no escaping references.");
          else if (states[q] == "timeout")
            result.lines.push_back("[TIMEOUT] " + where +
                                   "Keep ownership. Possible sequence for T*: "
                                   "timeout → destroy " +
                                   f +
                                   " → task access. If an unbounded wait is "
                                   "acceptable, consider " +
                                   pipeline + ".");
          else
            result.lines.push_back("[UNKNOWN] " + where +
                                   "Task completion is uncertain. "
                                   "Keep ownership. Consider " +
                                   pipeline + ".");
        }
      }
    }
  }
  return result;
}
} // namespace lifegraph::analysis
