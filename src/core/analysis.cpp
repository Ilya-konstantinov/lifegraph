#include "execution.hpp"
#include <algorithm>
#include <stdexcept>
#include <type_traits>

namespace lifegraph::core {
namespace {
// Only consider a local initialized by a single copy. A handle passed as
// an owner, moved, returned or copied again needs an API change of its own.
void collect(const Function &f, std::map<std::string, std::string> &labels) {
  Sites pinned(f.params.begin(), f.params.end());
  std::map<Slot, std::string> copies;
  for (const auto &[_, block] : f.blocks) {
    for (const auto &ins : block.instructions) {
      auto copy = copyDestination(ins.op);
      if (!copy.empty() && !copies.emplace(copy, ins.location).second)
        pinned.insert(copy);
      std::visit(
          [&](const auto &op) {
            using T = std::decay_t<decltype(op)>;
            if constexpr (std::is_same_v<T, Acquire>) {
              pinned.insert(op.src);
            } else if constexpr (std::is_same_v<T, Transfer> ||
                                 std::is_same_v<T, Weaken> ||
                                 std::is_same_v<T, Lock>) {
              pinned.insert(op.dst);
              pinned.insert(op.src);
            } else if constexpr (std::is_same_v<T, Alias>) {
              pinned.insert(op.dst);
              pinned.insert(op.owner);
              pinned.insert(op.target);
            } else if constexpr (std::is_same_v<T, FieldLoad>) {
              if (copy.empty())
                pinned.insert(op.dst);
            } else if constexpr (std::is_same_v<T, FieldStore>) {
              pinned.insert(op.src);
            } else if constexpr (std::is_same_v<T, PoolOp>) {
              pinned.insert(op.pool);
              if (!op.reads())
                pinned.insert(op.value);
            } else if constexpr (std::is_same_v<T, Call>) {
              pinned.insert(op.dst);
              pinned.insert(op.args.begin(), op.args.end());
            } else if constexpr (std::is_same_v<T, Return>) {
              pinned.insert(op.src);
            } else if constexpr (std::is_same_v<T, Allocate> ||
                                 std::is_same_v<T, Borrow>) {
              pinned.insert(op.dst);
            }
          },
          ins.op);
    }
  }
  for (const auto &[s, location] : copies) {
    const auto &v = f.slots.at(s);
    if (!pinned.contains(s) && !v.observesType && v.kind == Kind::Shared &&
        !v.name.empty() && v.name.front() != '<')
      labels[detail::site(f, s)] = f.name + "::" + v.name + " at " + location;
  }
}
bool complete(Status s) {
  return s == Status::Live || s == Status::Conditional;
}
} // namespace

Result analyze(const Program &program, const std::string &root) {
  Result result;
  Sites candidates;
  std::vector<const Function *> entries;
  for (const auto &[id, f] : program.functions) {
    if (root.empty() || root == f.name)
      entries.push_back(&f);
    collect(f, result.labels);
  }
  if (!root.empty() && entries.size() != 1)
    throw std::invalid_argument("Expected one definition of " + root +
                                ", found " + std::to_string(entries.size()));
  for (const auto &[site, _] : result.labels)
    candidates.insert(site);
  Sites active, blocked;
  std::vector<const Function *> replay;
  for (const auto *entry : entries) {
    auto run = detail::execute(program, *entry, candidates, {});
    if (complete(run.finding.status)) {
      auto &finding = run.finding;
      if (!finding.layouts.empty() && finding.layouts.size() <= 256) {
        auto proposal = place(finding.layouts, finding.conflicts);
        if (verifyPlacement(finding.layouts, finding.conflicts, proposal))
          finding.placement = std::move(proposal);
      }
      active.insert(run.reached.begin(), run.reached.end());
      result.requirements.insert(run.requirements.begin(),
                                 run.requirements.end());
      if (!run.reached.empty())
        replay.push_back(entry);
    } else
      blocked.insert(run.reached.begin(), run.reached.end());
    auto &finding = run.finding;
    if (finding.status == Status::Maybe && !finding.inputFields.empty()) {
      auto proof = detail::execute(program, *entry, {}, {},
                                   {.nonnull = finding.inputFields});
      if (complete(proof.finding.status))
        finding.nonnullSuffices = finding.inputFields;
    }
    result.findings.emplace(entry->id, std::move(run.finding));
  }
  result.fieldPlan = detail::planFields(program, result.findings);
  result.borrowPlan = detail::planFields(program, result.findings, true);
  std::erase_if(result.labels,
                [&](const auto &pair) { return !active.contains(pair.first); });
  for (const auto &key : blocked)
    if (active.contains(key))
      result.requirements.insert({key});
  if (active.empty()) {
    result.reason = "No eligible owner copies in completed entries";
    return result;
  }
  auto choice = selectOwners(active, result.requirements);
  if (!verifyOwners(active, result.requirements, choice)) {
    result.reason = "Selection budget or certificate failure";
    return result;
  }
  // Re-execute with all selected sites borrowed simultaneously. Check every
  // instruction boundary, including callee frames and automatic destruction.
  for (const auto *entry : replay) {
    auto before = detail::execute(program, *entry, candidates, {});
    auto after = detail::execute(program, *entry, candidates, choice.borrowed);
    if (!complete(after.finding.status) ||
        after.finding.paths != before.finding.paths ||
        after.finding.observations != before.finding.observations ||
        after.timeline != before.timeline || after.reached != before.reached ||
        after.paths != before.paths || after.consumed != before.consumed ||
        after.returns != before.returns) {
      result.reason = "Lifetime replay failed for " + entry->name;
      return result;
    }
  }
  result.selection = std::move(choice);
  result.replayed = true;
  return result;
}
} // namespace lifegraph::core
