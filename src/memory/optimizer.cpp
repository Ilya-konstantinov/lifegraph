#include "lifegraph/memory/optimizer.hpp"
#include "lifegraph/core/selection.hpp"

namespace lifegraph::memory {

nlohmann::json
optimize_copies(const std::map<std::string, std::string> &candidates,
                const std::set<std::set<std::string>> &constraints) {
  // Labels are for display only. Distinct slots may share a spelling.
  core::Sites sites;
  for (const auto &[id, label] : candidates)
    sites.insert(id);
  const auto solution = core::selectOwners(sites, constraints);
  return {{"status", solution.optimal ? "OPTIMAL" : "UNKNOWN"},
          {"kept", solution.kept},
          {"borrowed", solution.borrowed},
          {"cost", solution.kept.size()},
          {"states", solution.states}};
}

} // namespace lifegraph::memory
