#pragma once
#include "lifegraph/core/domain.hpp"
#include "lifegraph/graph/model.hpp"

namespace lifegraph::core::detail {
// Project the same heap used for access checks. Handles held by a local vector
// count as external owners. The vector itself has no application identity.
graph::Snapshot snapshot(const Function &,
                         const std::map<Slot, domain::Value> &,
                         const domain::Value &result, const domain::Fields &,
                         const domain::Objects &manual,
                         const domain::Objects &external,
                         const std::map<std::string, std::string> &names,
                         const std::set<std::string> &coallocated);
} // namespace lifegraph::core::detail
