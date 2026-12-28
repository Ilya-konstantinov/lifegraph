#pragma once
#include "lifegraph/graph/protocol.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::graph {
inline nlohmann::json protocolReport(const ProtocolResult &r) {
  return {{"status", r.status},   {"reason", r.reason},
          {"trace", r.trace},     {"states", r.states},
          {"repair", r.repair},   {"replay", r.replay},
          {"minimal", r.minimal}, {"candidates", r.candidates},
          {"trials", r.trials},   {"trial_states", r.trialStates}};
}
} // namespace lifegraph::graph
