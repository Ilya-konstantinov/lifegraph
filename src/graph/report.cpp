#include "lifegraph/graph/report.hpp"
#include "lifegraph/graph/reclamation.hpp"
#include "lifegraph/graph/rewrite.hpp"
#include <map>
#include <nlohmann/json.hpp>

namespace lifegraph::graph {
namespace {
using Json = nlohmann::json;
Json edges(const std::vector<Edge> &input) {
  Json rows = Json::array();
  for (const auto &e : input) {
    auto kind = e.relation == Relation::Shared   ? "shared"
                : e.relation == Relation::Unique ? "unique"
                : e.relation == Relation::Weak   ? "weak"
                                                 : "borrow";
    rows.push_back({{"source", e.source},
                    {"target", e.target},
                    {"label", e.label},
                    {"kind", kind},
                    {"location", e.location},
                    {"container", e.container}});
  }
  return rows;
}
Json recommendation(const Proposal &p) {
  using Action = Proposal::Action;
  if (p.action == Action::None)
    return nullptr;
  if (p.action == Action::Incomplete)
    return {{"status", "UNKNOWN"}};
  return {{"status", "REVIEW"},
          {"action", p.action == Action::Weaken ? "weaken" : "centralize"},
          {"weaken_fields", p.fields},
          {"central_owners", p.members}};
}
template <class T, class Key>
auto index(const std::vector<T> &values, Key key, Nodes &conflicts) {
  std::map<std::string, const T *> out;
  for (const auto &v : values) {
    auto [it, inserted] = out.emplace(key(v), &v);
    if (!inserted && *it->second != v)
      conflicts.insert(it->first);
  }
  for (const auto &id : conflicts)
    out.erase(id);
  return out;
}
} // namespace
Json report(const Snapshot &s) {
  auto l = evaluate(s);
  auto r = reclaim(s);
  Json cleanup = {{"strategy", r.strategy},
                  {"verified", r.verified},
                  {"layers", r.layers},
                  {"depth", r.depth},
                  {"peak_width", r.peakWidth},
                  {"strong_releases", r.strongReleases},
                  {"remainder", r.remainder},
                  {"deferred", r.deferred},
                  {"cuts", edges(r.cuts)},
                  {"reclaimed", r.reclaimed},
                  {"preconditions", r.preconditions}};
  return {{"function", s.function},
          {"reclamation", std::move(cleanup)},
          {"location", s.location},
          {"objects", s.objects},
          {"edges", edges(s.edges)},
          {"owners", s.owners},
          {"roots", s.roots},
          {"explicit_roots", s.explicitRoots},
          {"alive", l.alive},
          {"expired_weak", l.expiredWeak},
          {"possible_storage_retention", l.possibleStorageRetention},
          {"reachable", l.reachable},
          {"retained", l.retained},
          {"survivors", l.survivors},
          {"ownership_cycles", l.cycles},
          {"proposal", recommendation(propose(s, l))}};
}
Json report(const Facts &facts) {
  Nodes typeConflicts, snapshotConflicts;
  auto types =
      index(facts.types, [](const Type &t) { return t.id; }, typeConflicts);
  Json records = Json::object(), snapshots = Json::array();
  std::vector<Edge> links;
  for (const auto &[id, t] : types) {
    if (id.empty())
      continue;
    records[id] = {{"name", t->name}, {"location", t->location}};
    links.insert(links.end(), t->edges.begin(), t->edges.end());
  }
  auto schema = topology(links);
  Json review = Json::array();
  for (const auto &[id, fields] : schema.repeatedSharedLinks)
    review.push_back(
        {{"type", id}, {"fields", edges(fields)}, {"status", "REVIEW"}});
  for (const auto &s : facts.snapshots)
    snapshots.push_back(report(s));
  return {{"types", std::move(records)},
          {"fields", edges(links)},
          {"repeated_shared_links", std::move(review)},
          {"pointer_cycles", schema.pointerCycles},
          {"ownership_cycles", schema.ownershipCycles},
          {"snapshots", std::move(snapshots)},
          {"excluded_types", typeConflicts},
          {"excluded_snapshots", snapshotConflicts}};
}
} // namespace lifegraph::graph
