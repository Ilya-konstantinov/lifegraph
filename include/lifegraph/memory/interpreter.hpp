#pragma once

#include <nlohmann/json.hpp>

namespace lifegraph::memory {

// Accept a complete project index or its functions map. Incomplete indexes
// are rejected. Unsupported operations produce UNKNOWN for that entry only.
nlohmann::json analyze(const nlohmann::json &index);

} // namespace lifegraph::memory
