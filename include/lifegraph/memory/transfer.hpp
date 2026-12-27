#pragma once

#include <nlohmann/json.hpp>

namespace lifegraph::memory {

// Append the move review for each eligible container insertion to transfers.
void collect_transfers(const nlohmann::json &function,
                       nlohmann::json &transfers);

} // namespace lifegraph::memory
