#include "lifegraph/core/selection.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <numeric>
#include <utility>
#include <vector>

namespace lifegraph::core {
namespace {

using Index = std::size_t;
using Row = std::vector<Index>;
constexpr Index stateLimit = 50000;

// Find connected components of the site/requirement incidence graph. A row
// connects all of its sites. The union of independent optima is optimal since
// every row belongs to one component and cost is additive over distinct sites.
class Components {
  Row parent;
  Row size;

public:
  explicit Components(Index n) : parent(n), size(n, 1) {
    std::iota(parent.begin(), parent.end(), Index{0});
  }

  Index find(Index x) {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  }

  void join(Index a, Index b) {
    a = find(a);
    b = find(b);
    if (a == b)
      return;
    if (size[a] < size[b])
      std::swap(a, b);
    parent[b] = a;
    size[a] += size[b];
  }
};

// Rows initially contain global site indices. Renumber locally to keep the
// workspace proportional to this component even with many isolated sites.
bool solve(std::vector<Row> &rows, const std::vector<std::string> &sites,
           Selection &result) {
  Row keys, degree;
  std::map<Index, Index> local;
  for (auto &row : rows) {
    for (auto &id : row) {
      auto [it, added] = local.try_emplace(id, keys.size());
      if (added) {
        keys.push_back(id);
        degree.push_back(0);
      }
      id = it->second;
      ++degree[id];
    }
  }
  std::stable_sort(rows.begin(), rows.end(),
                   [](auto &a, auto &b) { return a.size() < b.size(); });
  for (auto &row : rows)
    std::stable_sort(row.begin(), row.end(),
                     [&](Index a, Index b) { return degree[a] > degree[b]; });

  std::vector<bool> live(keys.size());
  Row best;
  auto covered = [&](const Row &row) {
    return std::any_of(row.begin(), row.end(),
                       [&](Index i) { return live[i]; });
  };
  // Initial feasible solution. Prefer owners that occur in many constraints.
  for (const auto &row : rows)
    if (!covered(row)) {
      live[row.front()] = true;
      best.push_back(row.front());
    }
  std::fill(live.begin(), live.end(), false);

  // Every completion must hit the first uncovered row. Disjoint uncovered
  // rows each require a different additional owner. Use an explicit stack
  // so the depth of a large input does not determine the C++ stack size.
  struct Frame {
    Index row, next, bound;
  };
  std::vector<Frame> stack;
  Row chosen, seen(keys.size());
  while (true) {
    if (result.states == stateLimit)
      return false;
    ++result.states;
    Index first = rows.size(), bound = chosen.size();
    for (Index r = 0; r < rows.size() && bound < best.size(); ++r) {
      const auto &row = rows[r];
      if (covered(row))
        continue;
      if (first == rows.size())
        first = r;
      if (std::any_of(row.begin(), row.end(),
                      [&](Index i) { return seen[i] == result.states; }))
        continue;
      for (auto i : row)
        seen[i] = result.states;
      ++bound;
    }
    if (bound < best.size()) {
      if (first == rows.size())
        best = chosen;
      else
        stack.push_back({first, 0, bound});
    }
    while (!stack.empty()) {
      auto &frame = stack.back();
      if (chosen.size() == stack.size()) {
        live[chosen.back()] = false;
        chosen.pop_back();
      }
      if (frame.bound >= best.size() || frame.next == rows[frame.row].size()) {
        stack.pop_back();
        continue;
      }
      Index i = rows[frame.row][frame.next++];
      live[i] = true;
      chosen.push_back(i);
      break;
    }
    if (stack.empty())
      break;
  }

  for (auto site : best)
    result.kept.insert(sites[keys[site]]);
  return true;
}
} // namespace

bool verifyOwners(const Sites &candidates, const Constraints &requirements,
                  const Selection &selection) {
  if (!selection.optimal || candidates.contains("") ||
      selection.kept.size() + selection.borrowed.size() != candidates.size())
    return false;
  for (const auto &site : candidates)
    if (selection.kept.contains(site) == selection.borrowed.contains(site))
      return false;
  for (const auto &row : requirements) {
    bool covered = false;
    for (const auto &site : row) {
      if (!candidates.contains(site))
        return false;
      covered |= selection.kept.contains(site);
    }
    if (!covered)
      return false;
  }
  return true;
}

Selection selectOwners(const Sites &candidates,
                       const Constraints &requirements) {
  Selection result;
  auto unknown = [&] {
    return Selection{false, candidates, {}, result.states};
  };
  if (candidates.contains(""))
    return unknown();
  const std::vector<std::string> sites(candidates.begin(), candidates.end());
  std::map<std::string, Index> ids;
  for (Index i = 0; i < sites.size(); ++i)
    ids.emplace(sites[i], i);

  Components components(sites.size());
  std::vector<Row> rows;
  for (const auto &requirement : requirements) {
    if (requirement.empty())
      return unknown();
    auto &row = rows.emplace_back();
    for (const auto &site : requirement) {
      auto id = ids.find(site);
      if (id == ids.end())
        return unknown();
      row.push_back(id->second);
      components.join(row.front(), row.back());
    }
  }

  std::map<Index, std::vector<Row>> groups;
  for (auto &row : rows)
    groups[components.find(row.front())].push_back(std::move(row));
  if (groups.empty())
    result.states = 1;
  for (auto &[root, group] : groups)
    if (!solve(group, sites, result))
      return unknown();
  std::set_difference(candidates.begin(), candidates.end(), result.kept.begin(),
                      result.kept.end(),
                      std::inserter(result.borrowed, result.borrowed.end()));
  result.optimal = true;
  if (!verifyOwners(candidates, requirements, result))
    return unknown();
  return result;
}
} // namespace lifegraph::core
