#include "lifegraph/graph/field_audit.hpp"
#include "lifegraph/graph/analysis.hpp"
#include <algorithm>

namespace lifegraph::graph {
namespace {
using Json = nlohmann::json;
using Components = std::map<std::string, std::size_t>;

Components number(const Groups &cycles) {
  Components index;
  for (std::size_t i = 0; i < cycles.size(); ++i)
    for (const auto &v : cycles[i])
      index.emplace(v, i);
  return index;
}

bool cyclic(const Components &index, const std::string &u,
            const std::string &v) {
  return index.contains(u) && index.contains(v) && index.at(u) == index.at(v);
}

// Match snapshot edges strictly by field USR. Spelling and source lines are
// not stable identities, particularly for templates and internal linkage.
std::map<std::string, Json> witnesses(const Facts &facts) {
  std::map<std::string, Json> matches;
  for (const auto &s : facts.snapshots) {
    auto cycles = topology(s.edges).ownershipCycles;
    auto index = number(cycles);
    for (const auto &e : s.edges)
      if (e.relation == Relation::Shared && cyclic(index, e.source, e.target))
        matches[e.location].push_back(
            {{"function", s.function},
             {"location", s.location},
             {"source", e.source},
             {"target", e.target},
             {"component", cycles[index.at(e.source)]}});
  }
  return matches;
}

Json observation(const FieldAudit &a, const FieldUse &u) {
  Json row = {
      {"location", u.location}, {"function", u.function}, {"kind", u.kind}};
  if (!u.callee.empty()) {
    row["callee"] = u.callee;
    row["callee_usr"] = u.calleeId;
    if (u.parameter >= 0)
      row["parameter"] = u.parameter;
    if (auto it = a.bodies.find(u.calleeId); it != a.bodies.end())
      row["definitions"] = it->second;
    else
      row["body_unavailable"] = true;
  }
  if (u.indirect)
    row["dynamic_or_unresolved"] = true;
  return row;
}

struct Evidence {
  Nodes risks;
  bool traversal = false, write = false, read = false, directRead = false;
  Json effects = Json::array();

  // Follow mutable-reference forwarding through definitions from other TUs.
  // This is a finite syntactic closure, not a must-write summary.
  void collect(const FieldAudit &a, const std::set<FieldUse> &uses) {
    std::set<FieldParameter> seen;
    std::vector<FieldParameter> work;
    auto visit = [&](const FieldUse &u, bool direct) {
      if (u.kind == "mutable_ref") {
        risks.insert("mutable_reference");
        if (u.calleeId.empty() || !a.bodies.contains(u.calleeId))
          risks.insert("external_effect");
        else if (seen.emplace(u.calleeId, u.parameter).second)
          work.emplace_back(u.calleeId, u.parameter);
      } else if (u.kind == "write" || u.kind == "write_null" ||
                 u.kind == "initialize" || u.kind == "reset") {
        write = true;
      } else {
        read = true;
        directRead |= direct;
        if (u.kind == "address" || u.kind == "member_pointer" ||
            u.kind == "mutable_alias")
          risks.insert("alias_escape");
        if (u.kind == "mutable_receiver")
          risks.insert("receiver_mutation");
        if (u.kind == "by_value" || u.kind == "const_ref")
          risks.insert("handle_conversion");
        if (direct && u.kind == "loop_step")
          traversal = true;
      }
      if (u.indirect || u.kind == "unknown_call" ||
          (u.kind == "mutable_receiver" && !a.bodies.contains(u.calleeId)) ||
          (u.parameter >= 0 && !a.bodies.contains(u.calleeId)))
        risks.insert("external_effect");
    };
    for (const auto &u : uses)
      visit(u, true);
    while (!work.empty()) {
      auto p = work.back();
      work.pop_back();
      auto it = a.effects.find(p);
      if (it == a.effects.end())
        continue;
      for (const auto &u : it->second) {
        auto row = observation(a, u);
        row["function_usr"] = p.first;
        row["formal"] = p.second;
        effects.push_back(std::move(row));
        visit(u, false);
      }
    }
  }
};
} // namespace

nlohmann::json fieldAuditReport(const FieldAudit &a, const Facts &facts,
                                bool partial) {
  Json fields = Json::object(), candidates = Json::array();
  std::vector<Edge> edges;
  std::map<std::pair<std::string, std::string>, Nodes> pairs;
  Nodes conflicts;
  for (const auto &[id, variants] : a.fields) {
    if (variants.size() != 1) {
      conflicts.insert(id);
      continue;
    }
    const auto &f = *variants.begin();
    pairs[{f.source, f.target}].insert(id);
    if (f.relation == "shared" || f.relation == "unique" ||
        f.relation == "value")
      edges.push_back(
          {f.source, f.target, id, f.location,
           f.relation == "shared" ? Relation::Shared : Relation::Unique,
           f.container});
  }
  const auto groups = topology(edges).ownershipCycles;
  auto components = number(groups);
  const auto instances = witnesses(facts);
  Nodes traversed;
  std::map<FieldParameter, Nodes> arguments;
  for (const auto &[id, uses] : a.uses)
    for (const auto &u : uses) {
      if (u.kind == "loop_step")
        traversed.insert(id);
      if (u.kind == "mutable_ref" && !u.calleeId.empty())
        arguments[{u.calleeId, u.parameter}].insert(id);
    }
  for (const auto &[id, variants] : a.fields) {
    if (variants.size() != 1)
      continue;
    const auto &f = *variants.begin();
    Json uses = Json::array();
    auto observations = a.uses.find(id);
    if (observations != a.uses.end())
      for (const auto &u : observations->second)
        uses.push_back(observation(a, u));
    fields[id] = {{"name", f.name},         {"location", f.location},
                  {"source", f.source},     {"target", f.target},
                  {"relation", f.relation}, {"container", f.container},
                  {"uses", std::move(uses)}};
    if (f.relation != "shared")
      continue;
    auto symmetric = pairs[{f.target, f.source}];
    symmetric.erase(id);
    bool cyclicType = cyclic(components, f.source, f.target);
    bool cyclicInstance = instances.contains(id);
    Evidence evidence;
    if (observations != a.uses.end())
      evidence.collect(a, observations->second);
    else
      evidence.risks.insert("no_resolved_use");
    Nodes traversedPeers, sameFormal;
    for (const auto &peer : symmetric)
      if (traversed.contains(peer))
        traversedPeers.insert(peer);
    if (observations != a.uses.end())
      for (const auto &u : observations->second)
        if (u.kind == "mutable_ref" && !u.calleeId.empty())
          for (const auto &other : arguments.at({u.calleeId, u.parameter}))
            if (symmetric.contains(other))
              sameFormal.insert(other);
    if (evidence.traversal)
      evidence.risks.insert("traversal_lifetime");
    if (partial)
      evidence.risks.insert("skipped_units");
    if (f.container)
      evidence.risks.insert("element_operations");
    if (!cyclicInstance)
      evidence.risks.insert("no_instance_cycle_witness");
    if (!conflicts.empty())
      evidence.risks.insert("conflicting_declarations");
    std::string basis = "shared_declaration";
    if (cyclicInstance)
      basis = "snapshot_cycle";
    else if (evidence.traversal)
      basis = "loop_step";
    else if (!traversedPeers.empty() && !evidence.directRead)
      basis = "peer_traversal_only";
    else if (!sameFormal.empty())
      basis = "common_mutable_parameter";
    else if (cyclicType)
      basis = "type_cycle_only";
    Json candidate = {{"field", id},
                      {"review_basis", basis},
                      {"direct_read", evidence.directRead},
                      {"same_mutable_parameter", sameFormal},
                      {"traversed_peers", traversedPeers},
                      {"name", f.name},
                      {"location", f.location},
                      {"status", "REVIEW"},
                      {"edit_authorized", false},
                      {"alternatives", {"weak", "borrow"}},
                      {"type_cycle", cyclicType},
                      {"instance_cycle", cyclicInstance},
                      {"instance_witnesses",
                       cyclicInstance ? instances.at(id) : Json::array()},
                      {"symmetric_fields", symmetric},
                      {"traversal", evidence.traversal},
                      {"observed_write", evidence.write},
                      {"observed_read", evidence.read},
                      {"reference_effects", std::move(evidence.effects)},
                      {"risks", evidence.risks}};
    if (cyclicType) {
      auto component = components.at(f.source);
      candidate["type_component"] = groups[component];
      // Test the whole original SCC after deleting this declaration only.
      // A parallel edge alone already witnesses a remaining cycle.
      bool remaining = false;
      std::vector<Edge> reduced;
      for (const auto &e : edges)
        if (e.label != id && groups[component].contains(e.source) &&
            groups[component].contains(e.target)) {
          if (e.source == f.source && e.target == f.target) {
            remaining = true;
            break;
          }
          reduced.push_back(e);
        }
      candidate["breaks_type_component"] =
          !remaining && topology(reduced).ownershipCycles.empty();
    }
    candidates.push_back(std::move(candidate));
  }
  return {{"status", "REVIEW"},
          {"partial_input", partial},
          {"fields", std::move(fields)},
          {"candidates", std::move(candidates)},
          {"conflicts", conflicts},
          {"unresolved_members", a.unresolved},
          {"assumptions",
           {"Only supplied translation units and active project headers were "
            "indexed",
            "Check aliases, external clients, aggregate copies, callbacks and "
            "concurrent access",
            "Weak references require a surviving owner and checked lock at "
            "every use",
            "Borrows require a stable referent through the last access and no "
            "ownership transfer",
            "Recheck writers, API compatibility, destruction order and "
            "post-change lifetimes"}}};
}
} // namespace lifegraph::graph
