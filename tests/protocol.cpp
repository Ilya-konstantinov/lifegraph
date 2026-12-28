#include "lifegraph/graph/protocol.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <iostream>
#include <source_location>
#include <stdexcept>

using namespace lifegraph::graph;

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
  if (!condition)
    throw std::runtime_error("protocol test failed at line " +
                             std::to_string(where.line()));
}

void invalid(Protocol p) {
  try {
    checkProtocol(p);
  } catch (const std::invalid_argument &) {
    return;
  }
  throw std::runtime_error("invalid protocol accepted");
}

// Independent, unmerged permutation oracle. End depends only on begin,
// so any active callback can finish while drain waits.
void compareOrders() {
  Protocol p{{{"U", "unsubscribe", {}, {}, {}},
              {"B", "begin", "cb", {}, {"state"}},
              {"E", "end", "cb", {}, {}},
              {"D", "drain", {}, {}, {}},
              {"F", "destroy_field", {}, "state", {}},
              {"X", "destroy", {}, {}, {}},
              {"R", "release", {}, {}, {}}},
             {}};
  // The last two edges occur only in the candidate pool. U -> B is
  // a possible input assumption, never a repair that suppresses a callback.
  constexpr std::array<std::pair<int, int>, 10> options{{{0, 1},
                                                         {0, 3},
                                                         {0, 4},
                                                         {2, 4},
                                                         {3, 4},
                                                         {3, 5},
                                                         {4, 5},
                                                         {5, 6},
                                                         {0, 5},
                                                         {2, 5}}};
  std::array<bool, 1024> unsafe{};
  std::array<int, 7> pos{0, 1, 2, 3, 4, 5, 6};
  do {
    auto [u, b, e, d, f, x, r] = pos;
    if (b > e || (b < u && b < d && d < e))
      continue;
    if (f < u || (b < u && f < e) || x < f || x < d || r < x) {
      unsigned satisfied = 0;
      for (unsigned i = 0; i < options.size(); ++i) {
        auto [a, c] = options[i];
        if (pos[a] < pos[c])
          satisfied |= 1u << i;
      }
      // This unsafe permutation witnesses every subset of its order.
      for (unsigned subset = satisfied;; subset = (subset - 1) & satisfied) {
        unsafe[subset] = true;
        if (!subset)
          break;
      }
    }
  } while (std::next_permutation(pos.begin(), pos.end()));
  for (unsigned mask = 0; mask < 256; ++mask) {
    p.before.clear();
    for (unsigned i = 0; i < options.size(); ++i) {
      auto [a, b] = options[i];
      if (mask & (1u << i))
        p.before.emplace_back(p.events[a].id, p.events[b].id);
    }
    auto result = checkProtocol(p);
    require(result.status == (unsafe[mask] ? "unsafe" : "safe"));
    if (unsafe[mask]) {
      require(!result.trace.empty() && !result.repair.empty() &&
              result.replay == "safe");
      std::size_t best = options.size();
      for (unsigned add = 0; add < unsafe.size(); add += 2)
        if (!unsafe[mask | add])
          best = std::min<std::size_t>(best, std::popcount(add));
      require(result.minimal && result.repair.size() == best);
      p.before.insert(p.before.end(), result.repair.begin(),
                      result.repair.end());
      require(checkProtocol(p).status == "safe");
    }
  }
}

void checkBudgets() {
  // Both templates repeat transitive dependencies. Only X -> R is needed.
  Protocol p{{{"U", "unsubscribe", {}, {}, {}},
              {"D", "drain", {}, {}, {}},
              {"S", "stop", {}, {}, {}},
              {"X", "destroy", {}, {}, {}},
              {"R", "release", {}, {}, {}}},
             {{"U", "S"}, {"D", "S"}, {"S", "X"}}};
  auto exact = checkProtocol(p);
  require(exact.candidates == 4 && exact.trials == 4 && exact.minimal);
  require(exact.repair == std::vector<Order>{{"X", "R"}} &&
          exact.replay == "safe");
  auto limited = checkProtocol(p, 100000, 1);
  require(!limited.minimal && limited.trials == 1 && limited.replay == "safe" &&
          limited.repair.size() > 1);
  auto exhausted = checkProtocol(p, 7);
  require(!exhausted.minimal && exhausted.trialStates == 7 &&
          exhausted.replay == "safe");
  auto noSearch = checkProtocol(p, 100000, 0);
  require(!noSearch.minimal && !noSearch.trials && noSearch.replay == "safe");
  p.before.emplace_back("R", "X");
  auto impossible = checkProtocol(p);
  require(!impossible.minimal && impossible.repair.empty());
}

void checkMixedRepair() {
  // D -> F and E -> F would both introduce cycles. Since U already
  // suppresses B, only U -> F is needed from the second template.
  Protocol p{{{"U", "unsubscribe", {}, {}, {}},
              {"D", "drain", {}, {}, {}},
              {"B", "begin", "cb", {}, {"state"}},
              {"E", "end", "cb", {}, {}},
              {"F", "destroy_field", {}, "state", {}}},
             {{"U", "B"}, {"F", "E"}, {"F", "D"}}};
  require(checkProtocol(p, 100000, 0).repair.empty());
  auto result = checkProtocol(p);
  require(result.status == "unsafe" && result.minimal &&
          result.replay == "safe");
  require(result.repair == std::vector<Order>{{"U", "F"}});
}
} // namespace

int main() {
  compareOrders();
  checkBudgets();
  checkMixedRepair();
  Protocol p{{{"u", "unsubscribe", {}, {}, {}},
              {"s", "stop", {}, {}, {}},
              {"b", "begin", "cb", {}, {"state"}},
              {"e", "end", "cb", {}, {}},
              {"f", "destroy_field", {}, "state", {}}},
             {{"s", "b"}, {"b", "f"}, {"u", "f"}}};
  // u before b suppresses cb, but b before u leaves it active.
  auto result = checkProtocol(p);
  require(result.reason == "field_in_use" && result.trace.back() == "f");
  require(checkProtocol(p, 1).status == "unknown");
  p.before.emplace_back("u", "b");
  require(checkProtocol(p).status == "safe");
  p.before.emplace_back("e", "s");
  invalid(p);
  p.before = {{"unknown", "b"}};
  invalid(p);
  p.before = {{"b", "u"}, {"u", "d"}, {"d", "e"}, {"e", "f"}};
  p.events.push_back({"d", "drain", {}, {}, {}});
  result = checkProtocol(p);
  require(result.reason == "drain_deadlock" && result.repair.empty());
  p.before = {{"b", "u"}, {"u", "f"}, {"f", "e"}, {"e", "d"}};
  p.events[4].field = "other";
  require(checkProtocol(p).status == "safe");
  p.events.push_back({"x", "destroy", {}, {}, {}});
  p.before.emplace_back("d", "x");
  require(checkProtocol(p).status == "safe");
  p.events.push_back({"r", "release", {}, {}, {}});
  require(checkProtocol(p).reason == "release_before_destroy");
  p.before.emplace_back("x", "r");
  p.events.push_back({"b2", "begin", "second", {}, {"other"}});
  p.events.push_back({"e2", "end", "second", {}, {}});
  p.before.emplace_back("b2", "u");
  require(checkProtocol(p).reason == "field_in_use");
  p.events.pop_back();
  invalid(p);
  p.events.back().id = "u";
  invalid(p);
  invalid({});
  std::cout << "Protocol model checked against 256 partial orders\n";
}
