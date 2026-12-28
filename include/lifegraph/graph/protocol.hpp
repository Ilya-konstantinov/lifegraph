#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace lifegraph::graph {
struct ProtocolEvent {
  std::string id, kind, callback, field;
  std::vector<std::string> uses;
};
using Order = std::pair<std::string, std::string>;
struct Protocol {
  std::vector<ProtocolEvent> events;
  std::vector<Order> before;
};
struct ProtocolResult {
  std::string status, reason;
  std::vector<std::string> trace;
  std::size_t states = 0;
  std::vector<Order> repair;
  std::string replay;
  // Minimum number of additions among edges from the two teardown templates.
  bool minimal = false;
  std::size_t candidates = 0, trials = 0, trialStates = 0;
};

// Each callback denotes one invocation. Its begin implicitly precedes its end.
// Invalid models (including cycles) throw std::invalid_argument. A state budget
// exhaustion is unknown. A repair is returned only after a fresh safe replay.
// Exact minimization shares one additional state budget across at most
// trialLimit subsets. Template checks and final replay have independent limits.
ProtocolResult checkProtocol(const Protocol &, std::size_t limit = 100000,
                             std::size_t trialLimit = 256);
} // namespace lifegraph::graph
