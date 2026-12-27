#include "lifegraph/memory/optimizer.hpp"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace lifegraph::memory {

// Unit-cost minimum hitting set. Labels are for display only: unrelated slots
// may have the same spelling. UNKNOWN never recommends dropping an owner.
nlohmann::json
optimize_copies(const std::map<std::string, std::string> &candidates,
                const std::set<std::set<std::string>> &constraints) {
  using Index = std::size_t;
  using Row = std::vector<Index>;
  std::vector<std::string> keys;
  std::map<std::string, Index> index;
  for (const auto &entry : candidates) {
    index.emplace(entry.first, keys.size());
    keys.push_back(entry.first);
  }
  Index states = 0;
  auto unknown = [&]() -> nlohmann::json {
    return {{"status", "UNKNOWN"},
            {"kept", keys},
            {"borrowed", nlohmann::json::array()},
            {"cost", keys.size()},
            {"states", states}};
  };
  if (index.contains(""))
    return unknown();
  std::vector<Row> rows;
  Row degree(keys.size());
  for (const auto &constraint : constraints) {
    if (constraint.empty())
      return unknown();
    auto &row = rows.emplace_back();
    for (const auto &key : constraint) {
      auto pos = index.find(key);
      if (pos == index.end())
        return unknown();
      row.push_back(pos->second);
      ++degree[pos->second];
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
    if (states == 50000)
      return unknown();
    ++states;
    Index first = rows.size(), bound = chosen.size();
    for (Index r = 0; r < rows.size() && bound < best.size(); ++r) {
      const auto &row = rows[r];
      if (covered(row))
        continue;
      if (first == rows.size())
        first = r;
      if (std::any_of(row.begin(), row.end(),
                      [&](Index i) { return seen[i] == states; }))
        continue;
      for (auto i : row)
        seen[i] = states;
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
  // Replay the witness against the original USRs, independently of row order.
  std::set<std::string> kept;
  for (auto i : best)
    kept.insert(keys[i]);
  if (kept.size() != best.size())
    return unknown();
  for (const auto &constraint : constraints)
    if (std::none_of(constraint.begin(), constraint.end(),
                     [&](const auto &key) { return kept.contains(key); }))
      return unknown();
  std::vector<std::string> borrowed;
  for (const auto &key : keys)
    if (!kept.contains(key))
      borrowed.push_back(key);
  return {{"status", "OPTIMAL"},
          {"kept", kept},
          {"borrowed", borrowed},
          {"cost", kept.size()},
          {"states", states}};
}

} // namespace lifegraph::memory
