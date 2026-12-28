#include "shutdown.hpp"

#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Expr.h>

#include <set>

namespace lifegraph::core {
namespace {
// A direct free call has no receiver, argument effects or dynamic dispatch.
llvm::StringRef contract(const clang::Stmt *statement) {
  auto *call = llvm::dyn_cast<clang::CallExpr>(statement);
  if (!call || call->getNumArgs() || !call->getType()->isVoidType() ||
      !llvm::isa<clang::DeclRefExpr>(call->getCallee()->IgnoreParenImpCasts()))
    return {};
  auto *callee = call->getDirectCallee();
  if (!callee || llvm::isa<clang::CXXMethodDecl>(callee) ||
      callee->isNoReturn())
    return {};
  llvm::StringRef result;
  for (auto *attr : callee->specific_attrs<clang::AnnotateAttr>()) {
    auto text = attr->getAnnotation();
    if (!text.consume_front("lifegraph."))
      continue;
    if (!result.empty() || text.empty() || attr->args_size())
      return {};
    result = text;
  }
  return result;
}

bool fieldName(llvm::StringRef name) {
  return !name.empty() &&
         name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRST"
                                "UVWXYZ0123456789_") == llvm::StringRef::npos;
}
} // namespace

std::optional<graph::Protocol> shutdown(const clang::FunctionDecl *fn) {
  if (!fn || !fn->getReturnType()->isVoidType() ||
      llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(fn))
    return std::nullopt;
  auto *body = llvm::dyn_cast_or_null<clang::CompoundStmt>(fn->getBody());
  if (!body || body->size() < 2)
    return std::nullopt;

  // The registration comes first. Its invocation races the entire subsequent
  // sequence, so its begin/end must stay off the shutdown thread's chain.
  auto statement = body->body_begin();
  auto fields = contract(*statement++);
  if (!fields.consume_front("callback:"))
    return std::nullopt;
  std::set<std::string> uses;
  while (true) {
    auto [field, rest] = fields.split(',');
    if (!fieldName(field) || !uses.insert(field.str()).second)
      return std::nullopt;
    if (!fields.contains(','))
      break;
    fields = rest;
  }
  graph::Protocol model;
  model.events.push_back(
      {"begin", "begin", "callback", {}, {uses.begin(), uses.end()}});
  model.events.push_back({"end", "end", "callback", {}, {}});
  std::set<std::string> seen;
  for (; statement != body->body_end(); ++statement) {
    auto tag = contract(*statement);
    graph::ProtocolEvent event;
    event.id = tag.str();
    if (tag.consume_front("destroy_field:")) {
      if (!fieldName(tag))
        return std::nullopt;
      event.kind = "destroy_field";
      event.field = tag.str();
    } else if (tag == "stop" || tag == "unsubscribe" || tag == "drain" ||
               tag == "destroy" || tag == "release") {
      event.kind = tag.str();
    } else {
      return std::nullopt;
    }
    if (!seen.insert(event.id).second)
      return std::nullopt;
    if (model.events.size() > 2)
      model.before.emplace_back(model.events.back().id, event.id);
    model.events.push_back(std::move(event));
  }
  return model;
}
} // namespace lifegraph::core
