#include "lifegraph/graph/analysis.hpp"
#include <algorithm>
#include <iterator>
#include <map>
#include <stdexcept>

namespace lifegraph::graph {
bool owning(Relation r) {
  return r == Relation::Unique || r == Relation::Shared;
}
namespace {
using Links = std::map<std::string, std::vector<std::string>>;
struct Network {
  Links forward, reverse;
  void add(const Edge &e) {
    forward[e.source].push_back(e.target);
    reverse[e.target].push_back(e.source);
    forward.try_emplace(e.target);
    reverse.try_emplace(e.source);
  }
  // Iterative Kosaraju. Keep singleton components only for a self-loop.
  Groups cycles() const {
    Nodes seen;
    std::vector<std::string> order;
    for (const auto &[start, _] : forward) {
      if (!seen.insert(start).second)
        continue;
      std::vector<std::pair<std::string, size_t>> stack{{start, 0}};
      while (!stack.empty()) {
        auto &[v, i] = stack.back();
        const auto &out = forward.at(v);
        if (i == out.size()) {
          order.push_back(v);
          stack.pop_back();
        } else {
          const auto &next = out[i++];
          if (seen.insert(next).second)
            stack.emplace_back(next, 0);
        }
      }
    }
    Groups groups;
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
      if (!seen.erase(*it))
        continue;
      Nodes group{*it};
      std::vector<std::string> pending{*it};
      while (!pending.empty()) {
        auto v = pending.back();
        pending.pop_back();
        for (const auto &u : reverse.at(v))
          if (seen.erase(u)) {
            group.insert(u);
            pending.push_back(u);
          }
      }
      const auto &out = forward.at(*it);
      if (group.size() > 1 ||
          std::find(out.begin(), out.end(), *it) != out.end())
        groups.push_back(std::move(group));
    }
    std::sort(groups.begin(), groups.end());
    return groups;
  }
};

// Greatest fixed point of external support or at least one live predecessor.
Nodes prune(const Nodes &objects, const Network &strong,
            const std::vector<std::string> &owners) {
  std::map<std::string, size_t> counts;
  for (const auto &v : objects)
    counts[v] = 0;
  for (const auto &[v, in] : strong.reverse)
    counts.at(v) = in.size();
  for (const auto &v : owners)
    ++counts.at(v);
  Nodes remaining = objects;
  std::vector<std::string> pending;
  for (const auto &[v, n] : counts)
    if (!n)
      pending.push_back(v);
  while (!pending.empty()) {
    auto v = pending.back();
    pending.pop_back();
    remaining.erase(v);
    if (auto it = strong.forward.find(v); it != strong.forward.end())
      for (const auto &u : it->second)
        if (!--counts.at(u))
          pending.push_back(u);
  }
  return remaining;
}
} // namespace

Topology topology(const std::vector<Edge> &edges) {
  Network pointers, strong;
  for (const auto &e : edges) {
    pointers.add(e);
    if (owning(e.relation))
      strong.add(e);
  }
  Topology result{pointers.cycles(), strong.cycles(), {}};
  for (const auto &e : edges)
    if (e.relation == Relation::Shared && e.source == e.target && !e.container)
      result.repeatedSharedLinks[e.source].push_back(e);
  std::erase_if(result.repeatedSharedLinks,
                [](const auto &entry) { return entry.second.size() < 2; });
  return result;
}

Lifetime evaluate(const Snapshot &s) {
  Nodes objects(s.objects.begin(), s.objects.end());
  if (objects.size() != s.objects.size() || objects.contains(""))
    throw std::invalid_argument("Ambiguous object identity");
  auto check = [&](const auto &v) {
    if (!objects.contains(v))
      throw std::invalid_argument("Unknown object " + v);
  };
  Network strong, logical;
  for (const auto &v : s.owners)
    check(v);
  for (const auto &v : s.roots)
    check(v);
  for (const auto &e : s.edges) {
    check(e.source);
    check(e.target);
    if (owning(e.relation))
      strong.add(e);
    logical.add(e);
  }
  Lifetime result;
  result.alive = prune(objects, strong, s.owners);
  Nodes weak(s.weakObservers.begin(), s.weakObservers.end());
  for (const auto &edge : s.edges)
    if (edge.relation == Relation::Weak && result.alive.contains(edge.source))
      weak.insert(edge.target);
  for (const auto &v : weak) {
    check(v);
    if (!result.alive.contains(v))
      result.expiredWeak.insert(v);
  }
  for (const auto &v : s.makeShared) {
    check(v);
    if (result.expiredWeak.contains(v))
      result.possibleStorageRetention.insert(v);
  }
  result.survivors = prune(objects, strong, {});
  result.cycles = strong.cycles();
  auto pending = s.roots;
  while (!pending.empty()) {
    auto v = pending.back();
    pending.pop_back();
    if (!result.alive.contains(v) || !result.reachable.insert(v).second)
      continue;
    if (auto it = logical.forward.find(v); it != logical.forward.end())
      pending.insert(pending.end(), it->second.begin(), it->second.end());
  }
  std::set_difference(result.alive.begin(), result.alive.end(),
                      result.reachable.begin(), result.reachable.end(),
                      std::inserter(result.retained, result.retained.end()));
  return result;
}
} // namespace lifegraph::graph
