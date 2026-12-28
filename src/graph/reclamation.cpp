#include "lifegraph/graph/reclamation.hpp"
#include <algorithm>
#include <iterator>

namespace lifegraph::graph {
namespace {
using Links = std::map<std::string, std::vector<std::string>>;

void cascade(const Snapshot &s, const Nodes &alive, Reclamation &r) {
  Links out;
  std::map<std::string, std::size_t> incoming;
  for (const auto &v : alive)
    incoming[v] = 0;
  for (const auto &e : s.edges)
    if (owning(e.relation) && alive.contains(e.source)) {
      out[e.source].push_back(e.target);
      ++incoming.at(e.target);
    }
  Nodes ready;
  for (const auto &[v, n] : incoming)
    if (!n)
      ready.insert(v);
  r.remainder = alive;
  while (!ready.empty()) {
    Nodes next;
    r.peakWidth = std::max(r.peakWidth, ready.size());
    for (const auto &v : ready) {
      r.remainder.erase(v);
      for (const auto &u : out[v]) {
        ++r.strongReleases;
        if (--incoming.at(u) == 0)
          next.insert(u);
      }
    }
    r.layers.push_back(std::move(ready));
    ready = std::move(next);
  }
  r.depth = r.layers.size();
}

// Independent replay: a deletion must occur exactly one round after the
// last incoming live owner disappears. The residual must match the fixed point.
bool replay(const Snapshot &s, const Lifetime &before, const Reclamation &r) {
  if (r.remainder != before.survivors)
    return false;
  std::map<std::string, std::size_t> rank, last;
  for (std::size_t i = 0; i < r.layers.size(); ++i)
    for (const auto &v : r.layers[i])
      if (!before.alive.contains(v) || r.remainder.contains(v) ||
          !rank.emplace(v, i + 1).second)
        return false;
  if (rank.size() + r.remainder.size() != before.alive.size())
    return false;
  for (const auto &e : s.edges)
    if (owning(e.relation) && before.alive.contains(e.source) &&
        rank.contains(e.target)) {
      if (!rank.contains(e.source))
        return false;
      auto &n = last[e.target];
      n = std::max(n, rank.at(e.source));
    }
  for (const auto &[v, round] : rank)
    if (last[v] + 1 != round)
      return false;
  return true;
}

Nodes difference(const Nodes &a, const Nodes &b) {
  Nodes result;
  std::set_difference(a.begin(), a.end(), b.begin(), b.end(),
                      std::inserter(result, result.end()));
  return result;
}

bool defer(const Snapshot &s, const Lifetime &before, Reclamation &r) {
  // Conservatively protect all local owners even if root annotations omit
  // them. Unique targets cannot be pinned with an extra shared handle.
  Snapshot protectedView = s;
  auto &roots = protectedView.roots;
  roots.insert(roots.end(), s.owners.begin(), s.owners.end());
  for (const auto &e : s.edges)
    if (e.relation == Relation::Unique && before.alive.contains(e.source))
      roots.push_back(e.target);
  const auto keep = evaluate(protectedView).reachable;
  Nodes pins;
  for (const auto &group : before.cycles)
    if (!keep.contains(*group.begin()))
      pins.insert(group.begin(), group.end());
  if (pins.empty())
    return false;

  Snapshot edited = s;
  std::vector<Edge> cuts;
  std::erase_if(edited.edges, [&](const Edge &e) {
    if (e.relation != Relation::Shared || !pins.contains(e.source) ||
        !pins.contains(e.target))
      return false;
    cuts.push_back(e);
    return true;
  });
  const auto after = evaluate(edited);
  auto removed = difference(before.alive, after.alive);
  if (after.reachable != before.reachable ||
      !difference(keep, after.alive).empty() ||
      !difference(pins, removed).empty() ||
      !difference(after.survivors, before.survivors).empty())
    return false;
  // All members must remain available until the final clear. With strong
  // edges only being removed, this also covers every intermediate prefix.
  edited.owners.insert(edited.owners.end(), pins.begin(), pins.end());
  if (evaluate(edited).alive != before.alive)
    return false;
  r.deferred = std::move(pins);
  r.cuts = std::move(cuts);
  r.reclaimed = std::move(removed);
  return true;
}
} // namespace

Reclamation reclaim(const Snapshot &s) {
  auto before = evaluate(s);
  Reclamation r;
  cascade(s, before.alive, r);
  if (!replay(s, before, r))
    return r;
  if (before.alive.empty()) {
    r.strategy = "empty";
    r.verified = true;
    return r;
  }
  r.preconditions = {
      "Complete stable ownership graph with no aliases or hidden owners",
      "No concurrent use, resurrection, observable weak locks or destructor "
      "dependencies"};
  if (r.remainder.empty()) {
    r.strategy = "parallel_layers";
    r.preconditions.push_back("Release all external owners at a barrier and "
                              "queue destruction by round");
  } else {
    if (!defer(s, before, r))
      return r;
    r.strategy = "deferred_group";
    r.preconditions.push_back(
        "At the snapshot, pin every group member via a registry, clear exactly "
        "the listed shared handles, then release pins");
  }
  r.verified = true;
  return r;
}
} // namespace lifegraph::graph
