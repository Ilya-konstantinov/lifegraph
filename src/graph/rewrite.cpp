#include "lifegraph/graph/rewrite.hpp"
#include <bit>
#include <map>

namespace lifegraph::graph {
Proposal propose(const Snapshot &s, const Lifetime &before) {
  using Action = Proposal::Action;
  if (before.survivors.empty())
    return {};
  std::map<std::string, size_t> group;
  for (size_t i = 0; i < before.cycles.size(); ++i)
    for (const auto &node : before.cycles[i])
      group[node] = i;
  Nodes fields;
  for (const auto &e : s.edges)
    if (e.relation == Relation::Shared && group.contains(e.source) &&
        group.contains(e.target) && group.at(e.source) == group.at(e.target))
      fields.insert(e.location.empty() ? e.label : e.location);
  if (fields.empty() || fields.size() > 12 ||
      (s.objects.size() + s.edges.size()) * (1u << fields.size()) > 100000)
    return {Action::Incomplete, {}, {}};
  // Every use of one declaration changes together, including non-cycle uses.
  auto replay = [&](const Nodes &edits, const Nodes &central) {
    Snapshot changed = s;
    changed.owners.insert(changed.owners.end(), central.begin(), central.end());
    for (auto &e : changed.edges)
      if (e.relation == Relation::Shared &&
          edits.contains(e.location.empty() ? e.label : e.location))
        e.relation = Relation::Weak;
    const auto after = evaluate(changed);
    return after.alive == before.alive && after.survivors.empty();
  };
  Nodes best;
  for (unsigned mask = 1; mask < (1u << fields.size()); ++mask) {
    if (!best.empty() && size_t(std::popcount(mask)) >= best.size())
      continue;
    Nodes edits;
    unsigned bit = 1;
    for (const auto &field : fields) {
      if (mask & bit)
        edits.insert(field);
      bit <<= 1;
    }
    if (replay(edits, {}))
      best = std::move(edits);
  }
  if (!best.empty())
    return {Action::Weaken, best, {}};
  if (replay(fields, before.survivors))
    return {Action::Centralize, fields, before.survivors};
  return {Action::Incomplete, {}, {}};
}
} // namespace lifegraph::graph
