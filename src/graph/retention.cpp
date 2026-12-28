#include "lifegraph/graph/retention.hpp"
#include <algorithm>
#include <stdexcept>

namespace lifegraph::graph {
RetentionReport checkRetention(const Snapshot &snapshot, const Nodes &fields,
                               Relation replacement) {
  if (replacement != Relation::Weak && replacement != Relation::Borrow)
    throw std::invalid_argument("Expected weak or borrowed replacement");
  if (fields.contains(""))
    throw std::invalid_argument("Empty field identity");
  RetentionReport report;
  report.function = snapshot.function;
  report.location = snapshot.location;
  report.replacement = replacement;
  report.aliveBefore = evaluate(snapshot).alive;
  for (const auto &field : fields)
    report.fields.try_emplace(field);

  Snapshot edited = snapshot;
  std::map<std::string, std::vector<std::string>> strong;
  std::vector<const Edge *> changed;
  for (auto &edge : edited.edges) {
    if (owning(edge.relation))
      ++report.strongBefore;
    if (edge.relation == Relation::Shared && fields.contains(edge.location)) {
      edge.relation = replacement;
      ++report.fields.at(edge.location).instances;
      changed.push_back(&edge);
    }
    if (owning(edge.relation)) {
      ++report.strongAfter;
      strong[edge.source].push_back(edge.target);
    }
  }
  auto after = evaluate(edited);
  report.aliveAfter = std::move(after.alive);
  report.survivors = std::move(after.survivors);

  // Try no additional owners for every instance first. For singleton ties
  // prefer a sink (e.g. the tail in a forward list), then object names.
  using Key = std::pair<bool, std::string>;
  std::map<Key, std::vector<const Edge *>> trials;
  for (const auto *edge : changed) {
    if (!report.aliveBefore.contains(edge->source) ||
        report.survivors.contains(edge->target))
      continue;
    auto &witness = report.fields.at(edge->location).witness;
    if (report.survivors.contains(edge->source)) {
      if (!witness || std::tie(edge->source, edge->target, edge->label) <
                          std::tie(witness->edge.source, witness->edge.target,
                                   witness->edge.label))
        witness = RetentionWitness{*edge, {}, report.survivors};
    } else {
      trials[{strong.contains(edge->source), edge->source}].push_back(edge);
    }
  }
  for (auto &[key, edges] : trials) {
    const auto &source = key.second;
    std::erase_if(edges, [&](const Edge *e) {
      return report.fields.at(e->location).witness.has_value();
    });
    if (edges.empty())
      continue;
    // Alive({source}) = Alive({}) union Reach(source). The survivor set
    // is already closed under all remaining strong edges.
    Nodes alive = report.survivors;
    std::vector<std::string> pending{source};
    while (!pending.empty()) {
      auto node = std::move(pending.back());
      pending.pop_back();
      if (!alive.insert(node).second)
        continue;
      if (auto it = strong.find(node); it != strong.end())
        pending.insert(pending.end(), it->second.begin(), it->second.end());
    }
    for (const auto *edge : edges) {
      if (alive.contains(edge->target))
        continue;
      auto &witness = report.fields.at(edge->location).witness;
      if (!witness || std::tie(edge->source, edge->target, edge->label) <
                          std::tie(witness->edge.source, witness->edge.target,
                                   witness->edge.label))
        witness = RetentionWitness{*edge, {source}, alive};
    }
  }
  return report;
}
} // namespace lifegraph::graph
