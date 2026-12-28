#include "lifegraph/graph/copy_audit.hpp"

namespace lifegraph::graph {
nlohmann::json copyAuditReport(const CopyAudit &facts) {
  using Json = nlohmann::json;
  auto rows = Json::array();
  std::size_t review = 0, references = 0;
  for (auto &[key, site] : facts.sites) {
    auto reasons = site.blockers;
    if (!site.observes && site.blockers.empty())
      reasons.insert("no_observation");
    bool observer = reasons.empty();
    reasons.insert(site.hazards.begin(), site.hazards.end());
    Json uses = Json::array(), effects = Json::array();
    for (auto &[location, kind] : site.uses)
      uses.push_back({{"location", location}, {"use", kind}});
    for (auto &[location, kind] : site.effects)
      effects.push_back({{"location", location}, {"effect", kind}});
    Json row = {{"function", key.first},
                {"name", site.name},
                {"variable", site.variable},
                {"location", key.second},
                {"source", site.source},
                {"origin", site.origin},
                {"api", observer ? "OBSERVER" : "BLOCKED"},
                {"lifetime", "UNPROVEN"},
                {"status", reasons.empty() ? "REVIEW" : "BLOCKED"},
                {"reasons", reasons},
                {"assumptions", site.assumptions},
                {"uses", std::move(uses)},
                {"effects", std::move(effects)}};
    if (reasons.empty()) {
      ++review;
      row["suggestion"] =
          site.origin == "range" ? "const auto&" : "borrow pointee";
    }
    // A standard container copying from const& still needs the handle.
    // The local copy may be avoidable if the original slot cannot change.
    auto other = site.blockers;
    other.erase("handle_comparison");
    other.erase("container_owner_copy");
    bool ref = !site.blockers.empty() && other.empty() && site.sameHandle &&
               site.declaration && site.hazards.empty();
    if (ref) {
      ++references;
      row["handle_reference"] = {{"status", "REVIEW"},
                                 {"suggestion", "const auto&"},
                                 {"assumptions",
                                  {"stable_source_slot_through_all_uses",
                                   "source_and_destination_do_not_alias",
                                   "preserve_all_container_owner_copies"}}};
    }
    if ((reasons.empty() || ref) && !site.edit.file.empty())
      row["edit"] = {{"file", site.edit.file},
                     {"start", site.edit.start},
                     {"end", site.edit.end},
                     {"kind", site.origin == "range" ? "range_declaration"
                                                     : "declaration"}};
    if (!site.getArguments.empty() &&
        site.blockers == std::set<std::string>{"get_escape"} &&
        (site.hazards.empty() ||
         site.hazards == std::set<std::string>{"unknown_call_effect"})) {
      // Retain the lexical BLOCKED verdict. Only the linked, reparsed
      // program can establish that these raw arguments have no hidden uses.
      auto arguments = Json::array();
      bool exact = true;
      for (const auto &[loc, kind] : site.uses) {
        if (!kind.starts_with("get_"))
          continue;
        if (kind != "get_escape" || !site.getArguments.contains(loc)) {
          exact = false;
          break;
        }
        const auto &arg = site.getArguments.at(loc);
        arguments.push_back(
            {{"start", arg.start}, {"end", arg.end}, {"location", loc}});
      }
      if (exact && !arguments.empty() && !site.edit.file.empty())
        row["replay_edit"] = {{"file", site.edit.file},
                              {"start", site.edit.start},
                              {"end", site.edit.end},
                              {"kind", "declaration"},
                              {"arguments", std::move(arguments)}};
    }
    rows.push_back(std::move(row));
  }
  return {{"review", review},
          {"handle_references", references},
          {"blocked", rows.size() - review},
          {"copies", std::move(rows)}};
}
} // namespace lifegraph::graph
