#include "lifegraph/memory/transfer.hpp"

#include <string>
#include <utility>
#include <vector>

namespace lifegraph::memory {
namespace {

// Forward may-analysis on the projection of one local handle. A branch union
// retains all incoming states. There is deliberately no "kill" on an opaque
// reference: the handle itself could be observed later through an alias.
using Json = nlohmann::json;
enum State : unsigned { local = 1, escaped = 2, moved = 4 };
struct Branch {
  unsigned incoming, yes;
  bool hasElse;
};
std::string check(const Json &flow) {
  if (flow.at("issue") != "")
    return flow.at("issue");
  std::vector<Branch> branches;
  unsigned active = local;
  bool seen = false, ended = false;
  for (const auto &event : flow.at("events")) {
    std::string op = event.at("op"), site = event.at("location");
    if (ended)
      return "event outside block";
    if (op == "branch")
      branches.push_back({active, 0, false});
    else if (op == "else") {
      if (branches.empty() || branches.back().hasElse)
        return "incomplete branch";
      auto &b = branches.back();
      b.yes = active;
      b.hasElse = true;
      active = b.incoming;
    } else if (op == "join") {
      if (branches.empty() || !branches.back().hasElse)
        return "incomplete branch";
      active |= branches.back().yes;
      branches.pop_back();
    } else if (op == "exit")
      active = 0;
    else if (op == "append") {
      if (seen || active != local)
        return "cannot establish exclusive use of the local "
               "variable · " +
               site;
      seen = true;
      active = moved;
    } else if (op == "read" || op == "opaque") {
      if (active & moved)
        return "possible access to the variable after insertion · " + site;
      if (active && op == "opaque")
        active = escaped;
    } else if (op == "end")
      ended = true;
    else
      return "unknown effect · " + site;
  }
  if (!seen || !ended || !branches.empty())
    return "incomplete trace";
  return {};
}

} // namespace

void collect_transfers(const Json &fn, Json &transfers) {
  const auto &ir = fn.at("memory_ir");
  if (!ir.contains("sinks"))
    return;
  for (auto &sink : ir.at("sinks")) {
    if (sink.at("move") == true || sink.at("mode") != "shared" ||
        sink.at("method") != "push_back")
      continue;
    std::string why = "unsupported container or argument";
    if (sink.at("effect") == "possible_retention" && sink.contains("flow") &&
        sink.at("flow").is_object())
      why = check(sink.at("flow"));
    auto row = sink;
    row["function"] = fn.at("name");
    row["status"] = why.empty() ? "REVIEW" : "BLOCKED";
    if (why.empty()) {
      row["argument"] =
          "std::move(" + sink.at("source").get<std::string>() + ")";
      row["conditions"] = {
          "Check whether callers observe use_count and when the object is "
          "destroyed.",
          "Review allocator side effects and exception handling."};
    } else
      row["reason"] = why;
    transfers.push_back(std::move(row));
  }
}

} // namespace lifegraph::memory
