#include "joint.hpp"
#include "execution.hpp"
#include "lifegraph/graph/retention.hpp"
#include <algorithm>
#include <bit>
#include <nlohmann/json.hpp>

namespace lifegraph::core {
namespace {
using Json = nlohmann::json;
using detail::Run;
using graph::Relation;
using graph::Snapshot;

struct Edits {
  Sites local, raw, weak;
  void add(const Edits &other) {
    local.insert(other.local.begin(), other.local.end());
    raw.insert(other.raw.begin(), other.raw.end());
    weak.insert(other.weak.begin(), other.weak.end());
  }
  bool empty() const { return local.empty() && raw.empty() && weak.empty(); }
  Json report() const {
    return {{"local_borrow", local}, {"field_borrow", raw}, {"weaken", weak}};
  }
};

bool completed(Status s) {
  return s == Status::Live || s == Status::Conditional;
}

void replace(Snapshot &s, const Sites &fields, Relation relation) {
  for (auto &edge : s.edges)
    if (edge.relation == Relation::Shared && fields.contains(edge.location))
      edge.relation = relation;
}

// The only allowed graph differences before final cleanup are the declared
// relation changes and removal of local owner handles. For a terminal graph
// allow an entire unsupported component to disappear, but never silently
// accept a partial rewrite of an escaping graph.
bool sameGraph(Snapshot expected, const Snapshot &actual, const Edits &edits,
               bool terminal) {
  auto original = graph::evaluate(expected);
  replace(expected, edits.weak, Relation::Weak);
  replace(expected, edits.raw, Relation::Borrow);
  if (!terminal && !edits.local.empty()) {
    auto owners = expected.owners;
    for (const auto &name : actual.owners) {
      auto it = std::find(owners.begin(), owners.end(), name);
      if (it == owners.end())
        return false;
      owners.erase(it);
    }
    expected.owners = actual.owners;
  }
  auto projected = graph::evaluate(expected);
  if ((!terminal || !expected.owners.empty()) &&
      original.alive != projected.alive)
    return false;
  if (expected == actual)
    return true;
  return terminal && !expected.objects.empty() && expected.owners.empty() &&
         projected.alive.empty() && !original.survivors.empty() &&
         actual.objects.empty() && actual.owners.empty() &&
         actual.edges.empty() && actual.roots.empty();
}

std::string compare(const Function &fn, const Run &before, const Run &after,
                    const Edits &edits) {
  const auto &a = before.finding;
  const auto &b = after.finding;
  if (!completed(b.status) || a.status != b.status)
    return "incomplete replay: " + b.reason;
  if (a.paths != b.paths || before.paths != after.paths ||
      before.reached != after.reached || a.fieldsUsed != b.fieldsUsed ||
      a.inputFields != b.inputFields || a.sharedStores != b.sharedStores)
    return "changed paths or reached sites";
  if (before.observable != after.observable)
    return "changed live objects before cleanup";
  if (a.observations != b.observations || a.pointsTo != b.pointsTo ||
      before.returns != after.returns || before.consumed != after.consumed)
    return "changed observation, address, argument or result";
  auto controls = a.controls;
  // A local converted to a raw view no longer owns a control block. No
  // unrelated slot may lose one, even if it points to the same address.
  for (const auto &[slot, _] : a.controls)
    if (edits.local.contains(detail::site(fn, slot)))
      controls.erase(slot);
  if (controls != b.controls)
    return "changed control identity";
  if (a.snapshots.size() != b.snapshots.size() ||
      a.outcomes.size() != b.outcomes.size())
    return "changed graph coverage";
  for (std::size_t i = 0; i < a.snapshots.size(); ++i)
    if (!sameGraph(a.snapshots[i], b.snapshots[i], edits, false))
      return "changed pre-cleanup graph";
  for (std::size_t i = 0; i < a.outcomes.size(); ++i)
    if (!sameGraph(a.outcomes[i], b.outcomes[i], edits, true))
      return "changed surviving graph";
  return {};
}

struct Search {
  const Program &program;
  Sites candidates;
  std::map<std::string, Run> baseline;
  Json rejected = Json::array();
  std::size_t replays = 0;

  bool reject(const std::string &id, std::string why, const Edits &edits) {
    if (rejected.size() < 24) {
      auto item = edits.report();
      item["entry"] = id;
      item["reason"] = std::move(why);
      rejected.push_back(std::move(item));
    }
    return false;
  }

  bool check(const Sites &entries, const Edits &edits) {
    detail::Policy policy{.weakFields = edits.weak, .rawFields = edits.raw};
    for (const auto &id : entries) {
      const auto &fn = program.functions.at(id);
      const auto &prior = baseline.at(id);
      // Evaluate external retention after removing *all* selected strong
      // edges. Testing the raw subset in isolation could miss a witness.
      Sites rawStores;
      for (const auto &field : prior.finding.sharedStores)
        if (edits.raw.contains(field))
          rawStores.insert(field);
      if (!rawStores.empty()) {
        if (prior.finding.snapshots.empty())
          return reject(id, "raw store has no retention snapshot", edits);
        for (auto view : prior.finding.snapshots) {
          replace(view, edits.weak, Relation::Weak);
          auto test = graph::checkRetention(view, rawStores, Relation::Borrow);
          for (const auto &[field, info] : test.fields) {
            if (info.witness)
              return reject(
                  id, "external owner may outlive raw target: " + field, edits);
            if (!info.instances)
              return reject(
                  id, "raw store absent from retention snapshot: " + field,
                  edits);
          }
        }
      }
      auto after =
          detail::execute(program, fn, candidates, edits.local, policy);
      ++replays;
      if (auto why = compare(fn, prior, after, edits); !why.empty())
        return reject(id, why, edits);
      // Field changes can intentionally release a cycle during final
      // cleanup. The local edits may not change *any* lifetime on top of
      // the field-only replay, even during automatic destruction.
      if (edits.local.empty())
        continue;
      if (edits.raw.empty() && edits.weak.empty()) {
        if (prior.timeline != after.timeline)
          return reject(id, "changed local lifetime", edits);
      } else {
        auto fields = detail::execute(program, fn, candidates, {}, policy);
        ++replays;
        if (!compare(fn, prior, fields, {{}, edits.raw, edits.weak}).empty() ||
            fields.timeline != after.timeline)
          return reject(id, "local and field edits interact during cleanup",
                        edits);
      }
    }
    return true;
  }
};
} // namespace

Json jointReport(const Program &program, const Result &result) {
  Search search{program, {}, {}};
  Edits pool{result.replayed ? result.selection.borrowed : Sites{},
             result.borrowPlan.weaken, result.fieldPlan.weaken};
  for (const auto &[site, _] : result.labels)
    search.candidates.insert(site);
  Json excluded = Json::object(), components = Json::array();
  Sites conditional, blocked;
  for (const auto &[id, f] : result.findings) {
    if (f.status == Status::Conditional)
      conditional.insert(id);
    if (completed(f.status))
      continue;
    excluded[id] = f.status == Status::Invalid ? "INVALID"
                   : f.status == Status::Maybe ? "MAYBE"
                                               : "UNKNOWN";
    for (const auto &field : f.fieldsUsed)
      if (pool.raw.erase(field) + pool.weak.erase(field))
        blocked.insert(field);
  }
  // Prefer a lockable weak edge over a raw alternative for the same
  // declaration. An explicitly rejected weak trial is never converted to an
  // unchecked raw suggestion.
  Sites preferred;
  for (const auto &field : pool.weak)
    if (pool.raw.erase(field))
      preferred.insert(field);

  std::map<std::string, Sites> readers, touched;
  if (!pool.empty())
    for (const auto &[id, f] : result.findings) {
      if (!completed(f.status))
        continue;
      Sites options;
      for (const auto &field : f.fieldsUsed)
        if (pool.weak.contains(field) || pool.raw.contains(field))
          options.insert(field);
      if (options.empty() && pool.local.empty())
        continue;
      auto run = detail::execute(program, program.functions.at(id),
                                 search.candidates, {});
      for (const auto &key : run.reached)
        if (pool.local.contains(key))
          options.insert(key);
      if (options.empty())
        continue;
      for (const auto &key : options)
        readers[key].insert(id);
      touched[id] = std::move(options);
      search.baseline.emplace(id, std::move(run));
    }

  Edits proposal;
  Sites covered;
  while (!readers.empty()) {
    Sites options, entries, todo{readers.begin()->first};
    while (!todo.empty()) {
      auto key = todo.extract(todo.begin()).value();
      auto node = readers.extract(key);
      if (node.empty())
        continue;
      options.insert(key);
      for (const auto &id : node.mapped())
        if (entries.insert(id).second)
          for (const auto &next : touched.at(id))
            if (!options.contains(next))
              todo.insert(next);
    }
    std::size_t cost = 0, trials = 0;
    for (const auto &id : entries)
      cost += search.baseline.at(id).timeline.size() + 1;
    Edits accepted;
    std::string reason = "no compatible subset";
    if (options.size() > 12) {
      reason = "more than 12 connected proposals";
    } else {
      const auto limit = std::min<std::size_t>(256, 100000 / (2 * cost));
      for (int size = int(options.size());
           size && accepted.empty() && trials < limit; --size) {
        for (unsigned mask = 1; mask < (1u << options.size()) && trials < limit;
             ++mask) {
          if (std::popcount(mask) != size)
            continue;
          Edits trial;
          unsigned bit = 1;
          for (const auto &key : options) {
            if (mask & bit) {
              auto &set = pool.weak.contains(key)  ? trial.weak
                          : pool.raw.contains(key) ? trial.raw
                                                   : trial.local;
              set.insert(key);
            }
            bit <<= 1;
          }
          ++trials;
          if (search.check(entries, trial)) {
            accepted = std::move(trial);
            reason = "passed component replay";
            break;
          }
        }
      }
      if (accepted.empty() && trials == limit)
        reason = "component replay budget reached";
    }
    auto row = accepted.report();
    row["entries"] = entries;
    row["options"] = options;
    row["trials"] = trials;
    row["reason"] = reason;
    components.push_back(std::move(row));
    if (!accepted.empty()) {
      proposal.add(accepted);
      covered.insert(entries.begin(), entries.end());
    }
  }

  std::string reason = "No compatible proposal in the modeled scope";
  if (!proposal.empty()) {
    if (search.check(covered, proposal)) {
      reason = "Union replayed. Review external callers, lifetime assumptions "
               "and cleanup effects.";
    } else {
      proposal = {};
      covered.clear();
      reason = "Union replay failed. Component trials are not a plan.";
    }
  }
  auto out = proposal.report();
  out["status"] = proposal.empty() ? "NONE" : "REVIEW";
  out["scope"] = "completed CFG entries only";
  out["reason"] = reason;
  out["entries"] = covered;
  out["conditional"] = conditional;
  out["excluded"] = std::move(excluded);
  out["blocked_fields"] = blocked;
  out["preferred_weak"] = preferred;
  out["components"] = std::move(components);
  out["replays"] = search.replays;
  out["rejected"] = std::move(search.rejected);
  return out;
}
} // namespace lifegraph::core
