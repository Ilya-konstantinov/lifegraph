#include "lifegraph/core/count_analysis.hpp"
namespace lifegraph::core {
nlohmann::json countModelReport(const CountModel &m, const CountPlan &plan) {
  using Json = nlohmann::json;
  Json blocks = Json::array(), states = Json::array();
  for (const auto &[block, b] : m.blocks) {
    Json events = Json::array();
    for (const auto &e : b.events)
      events.push_back(
          {{"kind", e.kind}, {"location", e.location}, {"reason", e.reason}});
    blocks.push_back({{"id", block},
                      {"events", std::move(events)},
                      {"successors", b.successors}});
  }
  if (plan.status == "CHECKED")
    for (auto &s : plan.states)
      states.push_back(Json::array({s.block, s.original, s.edited, s.dead}));
  return {{"id", m.id},
          {"name", m.name},
          {"resource", m.resource},
          {"mode", m.mode},
          {"status", plan.status},
          {"reason", plan.reason},
          {"entry", m.entry},
          {"holds", m.holds},
          {"location", m.location},
          {"trials", plan.trials},
          {"steps", plan.steps},
          {"remove", plan.remove},
          {"witness", plan.witness},
          {"blocks", std::move(blocks)},
          {"states", std::move(states)}};
}
nlohmann::json countReport(const CountFacts &facts, const Program &program,
                           const std::string &root) {
  using Json = nlohmann::json;
  Json sites = Json::array(), models = Json::array(), excluded = Json::array();
  std::map<std::string, const CountModel *> byFunction;
  std::set<std::string> conflicts;
  for (const auto &m : facts.models) {
    if (!root.empty() && root != m.name)
      continue;
    auto [it, first] = byFunction.emplace(m.id, &m);
    if (!first && *it->second != m)
      conflicts.insert(m.id);
  }
  std::map<std::string, std::set<std::string>> locations;
  for (const auto &s : facts.sites) {
    if (!root.empty() && root != s.name)
      continue;
    if (s.kind == "acquire" || s.kind == "release") {
      sites.push_back({{"function", s.function},
                       {"name", s.name},
                       {"resource", s.resource},
                       {"kind", s.kind},
                       {"location", s.location},
                       {"callee", s.callee}});
      locations[s.location].insert(s.function);
      if (!byFunction.contains(s.function))
        excluded.push_back({{"function", s.function},
                            {"location", s.location},
                            {"reason", "no matching entry or owner contract"}});
    }
  }
  for (const auto &[id, ptr] : byFunction) {
    const auto &m = *ptr;
    auto plan = minimizeCounts(m);
    if (conflicts.contains(id) || program.conflicts.contains(id)) {
      plan = CountPlan{};
      plan.reason = "conflicting definitions or overlapping contracts";
    } else
      for (const auto &site : plan.remove)
        if (!locations.contains(site) ||
            locations.at(site) != std::set<std::string>{id}) {
          plan = CountPlan{};
          plan.reason = "ambiguous or missing operation origin";
          break;
        }
    models.push_back(countModelReport(m, plan));
  }
  return {{"sites", std::move(sites)},
          {"models", std::move(models)},
          {"excluded", std::move(excluded)}};
}
} // namespace lifegraph::core
