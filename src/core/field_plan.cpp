#include "execution.hpp"
#include "lifegraph/graph/analysis.hpp"
#include <bit>

namespace lifegraph::core::detail {
namespace {
bool completed(Status status) {
  return status == Status::Live || status == Status::Conditional;
}
bool residual(const Finding &f) {
  for (const auto &s : f.outcomes)
    if (!graph::evaluate(s).survivors.empty())
      return true;
  return false;
}
Sites candidates(const Finding &f, bool raw) {
  if (raw)
    return f.sharedStores;
  Sites options;
  for (const auto &s : f.outcomes) {
    const auto life = graph::evaluate(s);
    std::map<std::string, std::size_t> group;
    for (std::size_t i = 0; i < life.cycles.size(); ++i)
      for (const auto &node : life.cycles[i])
        group[node] = i;
    for (const auto &e : s.edges)
      if (e.relation == graph::Relation::Shared && group.contains(e.source) &&
          group.contains(e.target) && group.at(e.source) == group.at(e.target))
        options.insert(e.location);
  }
  return options;
}

bool equivalent(const Run &prior, const Run &replay, bool raw) {
  return completed(replay.finding.status) &&
         replay.finding.paths == prior.finding.paths &&
         replay.finding.observations == prior.finding.observations &&
         replay.finding.pointsTo == prior.finding.pointsTo &&
         replay.finding.controls == prior.finding.controls &&
         replay.finding.fieldsUsed == prior.finding.fieldsUsed &&
         replay.observable == prior.observable && replay.paths == prior.paths &&
         replay.consumed == prior.consumed && replay.returns == prior.returns &&
         (raw || !residual(replay.finding));
}

// One entry connects all candidate declarations it can access. Disjoint
// components can be searched independently because replay must preserve the
// accessed declarations. Validate the union again after solving.
using Runs = std::map<std::string, Run>;
bool replayGroup(const Program &p, const Runs &baseline, const Sites &entries,
                 const Sites &edits, bool raw, FieldPlan &plan) {
  Policy policy;
  (raw ? policy.rawFields : policy.weakFields) = edits;
  for (const auto &id : entries) {
    auto after = execute(p, p.functions.at(id), {}, {}, policy);
    ++plan.replays;
    if (!equivalent(baseline.at(id), after, raw)) {
      plan.witness = id;
      return false;
    }
  }
  return true;
}
Sites solve(const Program &p, const Runs &baseline, const Sites &entries,
            const Sites &options, bool raw, FieldPlan &plan) {
  auto block = [&](const char *why) {
    for (const auto &field : options)
      plan.blocked[field] = why;
    return Sites{};
  };
  if (entries.empty())
    return block("no completed entry to replay");
  std::size_t cost = 0, perTrial = 0;
  for (const auto &id : entries)
    perTrial += baseline.at(id).timeline.size() + 1;
  if (options.size() > 12)
    return block("more than 12 connected fields");
  for (unsigned width = 1; width <= options.size(); ++width) {
    for (unsigned mask = 1; mask < (1u << options.size()); ++mask) {
      if (unsigned(std::popcount(mask)) !=
          (raw ? options.size() + 1 - width : width))
        continue;
      if ((cost += perTrial) > 100000)
        return block("component replay budget exceeded");
      Sites edits;
      unsigned bit = 1;
      for (const auto &field : options) {
        if (mask & bit)
          edits.insert(field);
        bit <<= 1;
      }
      if (replayGroup(p, baseline, entries, edits, raw, plan))
        return edits;
    }
  }
  return block("no common edit passed replay");
}
} // namespace

FieldPlan planFields(const Program &program,
                     const std::map<std::string, Finding> &findings, bool raw) {
  FieldPlan plan;
  if (raw)
    plan.reason = "No modeled shared field stores";
  Sites remaining;
  for (const auto &[_, f] : findings)
    if (completed(f.status))
      remaining.merge(candidates(f, raw));
  if (remaining.empty())
    return plan;
  Runs baseline;
  std::map<std::string, Sites> readers;
  for (const auto &[id, f] : findings) {
    for (const auto &field : f.fieldsUsed) {
      if (!remaining.contains(field))
        continue;
      if (!completed(f.status)) {
        plan.excluded.insert(id);
        continue;
      }
      readers[field].insert(id);
      if (!baseline.contains(id))
        baseline.emplace(id,
                         execute(program, program.functions.at(id), {}, {}));
    }
  }
  while (!remaining.empty()) {
    Sites fields, entries, todo{*remaining.begin()};
    while (!todo.empty()) {
      auto field = todo.extract(todo.begin()).value();
      if (!remaining.erase(field))
        continue;
      fields.insert(field);
      for (const auto &id : readers[field])
        if (entries.insert(id).second)
          for (const auto &next : findings.at(id).fieldsUsed)
            if (remaining.contains(next))
              todo.insert(next);
    }
    auto edits = solve(program, baseline, entries, fields, raw, plan);
    if (edits.empty()) {
      plan.unresolved.merge(fields);
      continue;
    }
    plan.weaken.merge(edits);
    plan.entries.merge(entries);
  }
  if (plan.weaken.empty() ||
      !replayGroup(program, baseline, plan.entries, plan.weaken, raw, plan)) {
    plan.reason = "No common edit passed replay within the search budget";
    for (const auto &field : plan.weaken)
      plan.blocked[field] = "combined replay rejected";
    plan.unresolved.merge(plan.weaken);
    return plan;
  }
  plan.witness.clear();
  plan.reason =
      raw ? "Borrowed fields stayed valid at modeled checkpoints and did not "
            "escape. Check destructor effects and skipped callers."
          : "Replay preserved modeled uses and live sets before final cleanup. "
            "Review weak locking and destruction effects.";
  return plan;
}
} // namespace lifegraph::core::detail
