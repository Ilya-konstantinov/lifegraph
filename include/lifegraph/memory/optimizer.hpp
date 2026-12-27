#pragma once

#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>

namespace lifegraph::memory {

// Each constraint lists the slots that can keep an object alive. Retain at
// least one per constraint. On exhaustion, keep all slots and return UNKNOWN.
nlohmann::json
optimize_copies(const std::map<std::string, std::string> &candidates,
                const std::set<std::set<std::string>> &constraints);

} // namespace lifegraph::memory
