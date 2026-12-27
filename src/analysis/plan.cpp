#include "lifegraph/analysis/plan.hpp"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <queue>
#include <stdexcept>
#include <unordered_map>

namespace lifegraph::analysis {

Plan plan(const Order &preferred, const Constraints &before) {
  using Index = std::size_t;
  const Index n = preferred.size();
  std::unordered_map<std::string, Index> id;
  for (Index i = 0; i < n; ++i) {
    if (!id.emplace(preferred[i], i).second)
      throw std::invalid_argument("duplicate node: " + preferred[i]);
  }
  auto lookup = [&](const std::string &name) {
    auto it = id.find(name);
    if (it == id.end())
      throw std::invalid_argument("unknown node: " + name);
    return it->second;
  };

  std::vector<std::vector<Index>> next(n);
  std::vector<Index> degree(n);
  for (const auto &[a, b] : before) {
    auto u = lookup(a);
    auto v = lookup(b);
    next[u].push_back(v);
    ++degree[v];
  }

  std::priority_queue<Index, std::vector<Index>, std::greater<Index>> ready;
  for (Index i = 0; i < n; ++i)
    if (!degree[i])
      ready.push(i);

  Plan result;
  while (!ready.empty()) {
    auto u = ready.top();
    ready.pop();
    result.order.push_back(preferred[u]);
    for (auto v : next[u])
      if (--degree[v] == 0)
        ready.push(v);
  }
  if (result.order.size() == n)
    return result;

  // Every remaining node has a remaining predecessor. Following one per
  // node eventually repeats, even if the first node is downstream of a cycle.
  std::vector<Index> parent(n, n);
  for (Index u = 0; u < n; ++u)
    if (degree[u])
      for (auto v : next[u])
        parent[v] = std::min(parent[v], u);

  Index u = 0;
  while (!degree[u])
    ++u;
  std::vector<bool> seen(n);
  while (!seen[u]) {
    seen[u] = true;
    u = parent[u];
  }

  result.order.clear();
  result.cycle.push_back(preferred[u]);
  for (Index v = parent[u]; v != u; v = parent[v])
    result.cycle.push_back(preferred[v]);
  result.cycle.push_back(preferred[u]);
  std::reverse(result.cycle.begin(), result.cycle.end());
  return result;
}

} // namespace lifegraph::analysis
