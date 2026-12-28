#include "lifegraph/graph/protocol.hpp"

#include <algorithm>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace lifegraph::graph {
namespace {
using Index = std::size_t;
constexpr Index absent = std::string::npos;
using Table = std::map<std::string, Index>;

struct Model {
  const std::vector<ProtocolEvent> &events;
  std::vector<std::vector<Index>> predecessors;
  Table begins, ends, fields;
  std::map<std::string, std::vector<Index>> users;
  Index unsubscribe = absent, drain = absent, destroy = absent,
        release = absent;

  explicit Model(const Protocol &p)
      : events(p.events), predecessors(events.size()) {
    if (events.empty())
      throw std::invalid_argument("empty protocol");
    Table ids;
    Index stop = absent;
    for (Index i = 0; i < events.size(); ++i) {
      const auto &e = events[i];
      auto fail = [&](const std::string &why) {
        throw std::invalid_argument(why + " at event '" + e.id + "'");
      };
      if (e.id.empty() || !ids.emplace(e.id, i).second)
        fail("empty or duplicate id");
      const bool invocation = e.kind == "begin" || e.kind == "end";
      if (invocation != !e.callback.empty() ||
          (e.kind == "destroy_field") != !e.field.empty() ||
          (e.kind != "begin" && !e.uses.empty()))
        fail("incorrect callback, field or uses");
      if (invocation) {
        auto &table = e.kind == "begin" ? begins : ends;
        if (!table.emplace(e.callback, i).second)
          fail("duplicate callback " + e.kind);
        std::set<std::string> seen;
        for (const auto &field : e.uses) {
          if (field.empty() || !seen.insert(field).second)
            fail("empty or repeated field in uses");
          users[field].push_back(i);
        }
      } else if (e.kind == "destroy_field") {
        if (!fields.emplace(e.field, i).second)
          fail("duplicate field destruction");
      } else {
        Index *slot = nullptr;
        if (e.kind == "stop")
          slot = &stop;
        else if (e.kind == "unsubscribe")
          slot = &unsubscribe;
        else if (e.kind == "drain")
          slot = &drain;
        else if (e.kind == "destroy")
          slot = &destroy;
        else if (e.kind == "release")
          slot = &release;
        else
          fail("unknown kind " + e.kind);
        if (*slot != absent)
          fail("repeated " + e.kind);
        *slot = i;
      }
    }
    for (const auto &[name, start] : begins) {
      if (!ends.contains(name))
        throw std::invalid_argument("missing end for " + name);
      predecessors[ends.at(name)].push_back(start);
    }
    if (begins.size() != ends.size())
      throw std::invalid_argument("end without matching begin");
    for (const auto &[a, b] : p.before) {
      if (!ids.contains(a) || !ids.contains(b))
        throw std::invalid_argument("unknown event in before: " + a + ", " + b);
      predecessors[ids.at(b)].push_back(ids.at(a));
    }

    // Reject static cycles separately from a runtime wait on a callback.
    std::vector<std::vector<Index>> successors(events.size());
    std::vector<Index> counts;
    std::queue<Index> ready;
    for (Index i = 0; i < events.size(); ++i) {
      for (auto j : predecessors[i])
        successors[j].push_back(i);
      counts.push_back(predecessors[i].size());
      if (counts.back() == 0)
        ready.push(i);
    }
    Index visited = 0;
    while (!ready.empty()) {
      ++visited;
      for (auto j : successors[ready.front()])
        if (--counts[j] == 0)
          ready.push(j);
      ready.pop();
    }
    if (visited != events.size())
      throw std::invalid_argument("cyclic protocol order");
  }
};

// Done sets alone cannot distinguish a suppressed begin from a live one.
// Once end occurs the two histories have identical future behaviour.
constexpr char pending = 0, done = 1, active = 2;
struct Path {
  const Path *parent;
  Index event;
};

ProtocolResult explore(const Model &m, Index limit) {
  ProtocolResult result;
  std::unordered_map<std::string, Path> seen;
  std::queue<const decltype(seen)::value_type *> work;
  auto fail = [&](const Path *path, Index event, std::string reason) {
    result.status = "unsafe";
    result.reason = std::move(reason);
    if (event != absent)
      result.trace.push_back(m.events[event].id);
    while (path->parent) {
      result.trace.push_back(m.events[path->event].id);
      path = path->parent;
    }
    std::reverse(result.trace.begin(), result.trace.end());
    result.states = seen.size();
    return result;
  };
  work.push(&*seen.emplace(std::string(m.events.size(), pending),
                           Path{nullptr, absent})
                  .first);
  bool truncated = false;
  while (!work.empty()) {
    const auto &[state, path] = *work.front();
    work.pop();
    const auto occurred = [&](Index j) {
      return j != absent && state[j] != pending;
    };
    const bool running = state.find(active) != std::string::npos;
    bool progressed = false;
    for (Index i = 0; i < state.size(); ++i) {
      if (occurred(i) || !std::ranges::all_of(m.predecessors[i], occurred))
        continue;
      const auto &e = m.events[i];
      if (i == m.drain && running)
        continue;
      progressed = true;
      if (e.kind == "destroy_field" && m.users.contains(e.field)) {
        for (auto j : m.users.at(e.field))
          if (state[j] == active)
            return fail(&path, i, "field_in_use");
        if (!occurred(m.unsubscribe))
          return fail(&path, i, "field_before_unsubscribe");
      }
      if (i == m.destroy) {
        if (running)
          return fail(&path, i, "callback_in_flight");
        if (!occurred(m.unsubscribe))
          return fail(&path, i, "destroy_before_unsubscribe");
        if (!occurred(m.drain))
          return fail(&path, i, "destroy_before_drain");
        for (const auto &[_, j] : m.fields)
          if (!occurred(j))
            return fail(&path, i, "destroy_before_fields");
      }
      if (i == m.release && !occurred(m.destroy))
        return fail(&path, i, "release_before_destroy");

      auto next = state;
      next[i] = done;
      if (e.kind == "begin" && !occurred(m.unsubscribe))
        next[i] = active;
      if (e.kind == "end")
        next[m.begins.at(e.callback)] = done;
      if (seen.size() == limit) {
        truncated |= !seen.contains(next);
        continue;
      }
      // Rehashing an unordered_map preserves pointers to its elements.
      auto [it, inserted] = seen.emplace(std::move(next), Path{&path, i});
      if (inserted)
        work.push(&*it);
    }
    if (!progressed && state.find(pending) != std::string::npos)
      return fail(&path, absent, "drain_deadlock");
  }
  result.states = seen.size();
  result.status = truncated ? "unknown" : "safe";
  if (truncated)
    result.reason = "state_limit";
  return result;
}

// Try a teardown barrier first. When a drain cannot move before a field,
// order only the callbacks that actually use it. Neither template is minimal.
std::vector<Order> constraints(const Model &m, bool barrier) {
  std::vector<Order> edges;
  auto order = [&](Index a, Index b) {
    if (a == absent || b == absent)
      return;
    const auto &pred = m.predecessors[b];
    if (std::find(pred.begin(), pred.end(), a) == pred.end())
      edges.emplace_back(m.events[a].id, m.events[b].id);
  };
  if (barrier) {
    order(m.unsubscribe, m.drain);
  } else {
    order(m.unsubscribe, m.destroy);
    for (const auto &[_, end] : m.ends)
      order(end, m.destroy);
  }
  order(m.drain, m.destroy);
  for (const auto &[field, i] : m.fields) {
    if (m.users.contains(field)) {
      if (barrier)
        order(m.drain, i);
      else {
        order(m.unsubscribe, i);
        for (auto j : m.users.at(field))
          order(m.ends.at(m.events[j].callback), i);
      }
    }
    order(i, m.destroy);
  }
  order(m.destroy, m.release);
  return edges;
}

ProtocolResult replay(const Protocol &p, const std::vector<Order> &edges,
                      Index limit) {
  Protocol candidate = p;
  candidate.before.insert(candidate.before.end(), edges.begin(), edges.end());
  try {
    return explore(Model(candidate), limit);
  } catch (const std::invalid_argument &) {
    // All endpoints come from the validated model. The new edges form a cycle.
    ProtocolResult result;
    result.status = "cyclic";
    return result;
  }
}

// Enumerate combinations lexicographically at each cardinality. A cyclic
// candidate is inadmissible. An unknown check leaves a gap in the proof.
void minimize(const Protocol &p, const std::vector<Order> &pool, Index limit,
              Index trialLimit, ProtocolResult &result) {
  const Index upper =
      result.repair.empty() ? pool.size() + 1 : result.repair.size();
  for (Index size = 1; size < upper; ++size) {
    std::vector<Index> indices(size);
    std::iota(indices.begin(), indices.end(), Index{0});
    while (true) {
      if (result.trials == trialLimit || result.trialStates == limit)
        return;
      std::vector<Order> edges;
      for (Index i : indices)
        edges.push_back(pool[i]);
      ++result.trials;
      auto trial = replay(p, edges, limit - result.trialStates);
      result.trialStates += trial.states;
      if (trial.status == "unknown")
        return;
      if (trial.status == "safe") {
        result.repair = std::move(edges);
        result.minimal = true;
        return;
      }
      Index j = size;
      while (j && indices[j - 1] == pool.size() - size + j - 1)
        --j;
      if (!j)
        break;
      ++indices[j - 1];
      for (; j < size; ++j)
        indices[j] = indices[j - 1] + 1;
    }
  }
  // An existing safe template is optimal if all smaller subsets failed.
  result.minimal = !result.repair.empty();
}
} // namespace

ProtocolResult checkProtocol(const Protocol &p, std::size_t limit,
                             std::size_t trialLimit) {
  if (!limit)
    throw std::invalid_argument("state limit must be positive");
  Model m(p);
  auto result = explore(m, limit);
  if (result.status != "unsafe")
    return result;

  std::set<Order> pool;
  for (bool barrier : {true, false}) {
    auto edges = constraints(m, barrier);
    pool.insert(edges.begin(), edges.end());
    if (!edges.empty() &&
        (result.repair.empty() || edges.size() < result.repair.size()) &&
        replay(p, edges, limit).status == "safe")
      result.repair = std::move(edges);
  }
  result.candidates = pool.size();
  minimize(p, {pool.begin(), pool.end()}, limit, trialLimit, result);
  if (!result.repair.empty()) {
    result.replay = replay(p, result.repair, limit).status;
    if (result.replay != "safe") {
      result.repair.clear();
      result.minimal = false;
    }
  }
  return result;
}
} // namespace lifegraph::graph
