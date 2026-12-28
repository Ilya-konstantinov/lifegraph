#pragma once
#include <map>
#include <set>
#include <vector>

namespace lifegraph::graph {
// Greatest fixed point of external support or at least one live predecessor.
// Include each strong edge once per handle, even for parallel edges.
template <class T>
std::set<T> supported(std::set<T> objects,
                      const std::map<T, std::vector<T>> &out,
                      const std::set<T> &owners) {
  std::map<T, std::size_t> counts;
  for (const auto &v : objects)
    counts[v] = owners.contains(v);
  for (const auto &[_, targets] : out)
    for (const auto &t : targets)
      ++counts.at(t);
  std::vector<T> pending;
  for (const auto &[v, n] : counts)
    if (!n)
      pending.push_back(v);
  while (!pending.empty()) {
    auto v = std::move(pending.back());
    pending.pop_back();
    objects.erase(v);
    if (auto it = out.find(v); it != out.end())
      for (const auto &u : it->second)
        if (!--counts.at(u))
          pending.push_back(u);
  }
  return objects;
}
} // namespace lifegraph::graph
