#include "lifegraph/analysis/repair.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace lifegraph::analysis {

// Uniform-cost search: any repair must break at least one arc of the current
// cycle. All parallel edges of that arc must go together, each at unit cost.
Repair repair(const Order &preferred, const Constraints &before,
              const std::vector<bool> &removable) {
  if (before.size() != removable.size())
    throw std::invalid_argument("repair mask size differs from edge count");

  using Edge = Constraints::value_type;
  using State = std::vector<std::size_t>;
  std::map<Edge, State> groups;
  Constraints fixed;
  for (std::size_t i = 0; i < before.size(); ++i) {
    groups[before[i]].push_back(i);
    if (!removable[i])
      fixed.push_back(before[i]);
  }
  auto initial = plan(preferred, before);
  if (initial.cycle.empty())
    return {{}, std::move(initial.order), false};
  if (!plan(preferred, fixed).cycle.empty())
    return {{}, {}, false};

  auto cheaper = [](const State &a, const State &b) {
    if (a.size() != b.size())
      return a.size() < b.size();
    return a < b;
  };
  // A state's parents all have strictly lower cost, so a popped state
  // can never be generated again. Only the frontier needs deduplication.
  std::set<State, decltype(cheaper)> frontier;
  frontier.emplace();
  constexpr std::size_t budget = 4096;
  std::size_t generated = 1;
  while (!frontier.empty()) {
    auto removed = frontier.extract(frontier.begin()).value();
    Plan current;
    if (removed.empty())
      current = std::move(initial);
    else {
      Constraints active;
      active.reserve(before.size() - removed.size());
      auto skip = removed.begin();
      for (std::size_t i = 0; i < before.size(); ++i) {
        if (skip != removed.end() && *skip == i)
          ++skip;
        else
          active.push_back(before[i]);
      }
      current = plan(preferred, active);
    }
    if (current.cycle.empty())
      return {std::move(removed), std::move(current.order), false};

    const auto &cycle = current.cycle;
    for (std::size_t i = 1; i < cycle.size(); ++i) {
      const auto &group = groups.at({cycle[i - 1], cycle[i]});
      if (std::any_of(group.begin(), group.end(),
                      [&](auto j) { return !removable[j]; }))
        continue;
      State child = removed;
      child.insert(child.end(), group.begin(), group.end());
      std::sort(child.begin(), child.end());
      if (frontier.insert(std::move(child)).second && ++generated > budget)
        return {{}, {}, true};
    }
  }
  return {{}, {}, false};
}

} // namespace lifegraph::analysis
