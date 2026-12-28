#include "lifegraph/graph/parameters.hpp"

#include <deque>
#include <nlohmann/json.hpp>

namespace lifegraph::graph {
namespace {
using Json = nlohmann::json;
using Reverse = std::map<ParameterId, std::set<ParameterId>>;

// Union over transitively reachable callees, including recursive groups.
std::set<ParameterId> closure(const Reverse &callers,
                              std::set<ParameterId> seeds) {
  std::deque<ParameterId> queue(seeds.begin(), seeds.end());
  while (!queue.empty()) {
    auto id = queue.front();
    queue.pop_front();
    if (auto it = callers.find(id); it != callers.end())
      for (const auto &parent : it->second)
        if (seeds.insert(parent).second)
          queue.push_back(parent);
  }
  return seeds;
}
} // namespace

nlohmann::json parameterReport(const ParameterFacts &facts) {
  Reverse callers;
  std::set<ParameterId> blocked, observed, nullable, hazardous;
  std::map<ParameterId, std::set<std::string>> reasons;
  for (auto &[id, p] : facts.definitions) {
    auto &why = reasons[id];
    why = p.blockers;
    if (facts.addressed.contains(id.first))
      why.insert("address_taken");
    for (auto &next : p.forwards) {
      callers[next].insert(id);
      if (!facts.definitions.contains(next))
        why.insert("missing_definition");
    }
    if (!why.empty())
      blocked.insert(id);
    if (p.observes)
      observed.insert(id);
    if (p.nullable)
      nullable.insert(id);
    if (!p.hazards.empty())
      hazardous.insert(id);
    // A caller which only forwards needs the callee signature changed too.
    if (auto it = facts.calls.find(id); it != facts.calls.end())
      for (auto &[site, origin] : it->second)
        if (origin != "local" && origin != "parameter") {
          hazardous.insert(id);
          why.insert(origin);
        }
  }
  observed = closure(callers, std::move(observed));
  nullable = closure(callers, std::move(nullable));
  hazardous = closure(callers, std::move(hazardous));
  for (auto &[id, p] : facts.definitions)
    if (!observed.contains(id)) {
      blocked.insert(id);
      reasons[id].insert("no_observation");
    }
  blocked = closure(callers, std::move(blocked));

  Json rows = Json::array();
  size_t review = 0;
  for (auto &[id, p] : facts.definitions) {
    auto &why = reasons[id];
    why.insert(p.hazards.begin(), p.hazards.end());
    Json calls = Json::array(), uses = Json::array(), forwards = Json::array();
    if (auto it = facts.calls.find(id); it != facts.calls.end())
      for (auto &[site, origin] : it->second) {
        calls.push_back({{"location", site}, {"origin", origin}});
      }
    for (auto &[site, use] : p.uses)
      uses.push_back({{"location", site}, {"use", use}});
    for (auto &next : p.forwards) {
      forwards.push_back({{"function", next.first}, {"index", next.second}});
      if (blocked.contains(next))
        why.insert("blocked_forward");
      if (hazardous.contains(next))
        why.insert("callee_effect");
    }
    review += why.empty();
    Json row = {{"function", id.first},
                {"index", id.second},
                {"name", p.name},
                {"parameter", p.parameter},
                {"location", p.location},
                {"type", p.type},
                {"passing", p.passing},
                {"lifetime", "UNPROVEN"},
                {"api", blocked.contains(id) ? "BLOCKED" : "OBSERVER"},
                {"status", why.empty() ? "REVIEW" : "BLOCKED"},
                {"reasons", why},
                {"calls", std::move(calls)},
                {"uses", std::move(uses)},
                {"forwards", std::move(forwards)}};
    if (why.empty())
      row["suggestion"] = nullable.contains(id) ? "T*" : "const T& or T*";
    rows.push_back(std::move(row));
  }
  return {{"review", review},
          {"blocked", rows.size() - review},
          {"parameters", std::move(rows)}};
}
} // namespace lifegraph::graph
