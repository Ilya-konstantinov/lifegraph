#include "lifegraph/core/count_analysis.hpp"
#include <algorithm>
#include <bit>
#include <deque>
#include <optional>

namespace lifegraph::core {
namespace {
using Sites = std::set<std::string>;
enum class Outcome { Closed, Rejected, Unknown };

// The caller's independent hold cannot be consumed. A zero initial count
// denotes a newly created resource, distinguished from the final zero.
struct Replay {
  const CountModel &model;
  CountPlan &plan;
  std::size_t spent = 0;
  static constexpr std::size_t maxWork = 2'000'000;
  static constexpr std::size_t maxStates = 8192;

  Outcome run(const Sites &remove) {
    ++plan.trials;
    plan.states.clear();
    plan.witness.clear();
    plan.reason.clear();
    CountState start{model.entry, model.holds, model.holds, false};
    std::map<CountState, CountState> parent;
    std::deque<CountState> pending{start};
    plan.states.insert(start);
    bool terminal = false;
    while (!pending.empty()) {
      auto state = pending.front();
      pending.pop_front();
      const auto &block = model.blocks.at(state.block);
      auto reject = [&](std::string reason,
                        Outcome verdict = Outcome::Rejected) {
        plan.reason = std::move(reason);
        auto n = state;
        for (;;) {
          plan.witness.push_back(n.block);
          if (n == start)
            break;
          n = parent.at(n);
        }
        std::ranges::reverse(plan.witness);
        return verdict;
      };
      auto next = state;
      spent += 1 + block.events.size() + block.successors.size();
      plan.steps = spent;
      if (spent > maxWork)
        return reject("counter replay work limit", Outcome::Unknown);
      for (const auto &event : block.events) {
        if (event.kind == "unknown")
          return reject(event.reason.empty() ? "unsupported count effect"
                                             : event.reason,
                        Outcome::Unknown);
        if (next.dead)
          return reject("operation after final release at " + event.location);
        if (model.mode == "stable_copy") {
          unsigned expected = event.kind == "acquire" ? 1 : 2;
          if (next.original != expected ||
              (!remove.empty() && next.edited != 1))
            return reject("operation outside a single copy lifetime at " +
                          event.location);
        }
        const bool keep = !remove.contains(event.location);
        if (event.kind == "acquire") {
          ++next.original;
          if (keep)
            ++next.edited;
        } else if (event.kind == "release") {
          if (next.original <= model.holds ||
              (keep && next.edited <= model.holds))
            return reject("release without a matching local hold at " +
                          event.location);
          --next.original;
          if (keep)
            --next.edited;
          next.dead = next.original == 0;
        } else if (event.kind == "use") {
          if (!next.original || !next.edited)
            return reject("use without an owner at " + event.location);
        } else
          return reject("unsupported count event", Outcome::Unknown);
        if (next.edited > next.original ||
            bool(next.original) != bool(next.edited))
          return reject("changed count lifetime at " + event.location);
      }
      if (block.successors.empty()) {
        terminal = true;
        if (next.original != model.holds || next.edited != model.holds)
          return reject("unbalanced count at exit");
      }
      for (auto dst : block.successors) {
        next.block = dst;
        if (plan.states.insert(next).second) {
          if (plan.states.size() > maxStates)
            return reject("counter state limit", Outcome::Unknown);
          parent.emplace(next, state);
          pending.push_back(next);
        }
      }
    }
    if (!terminal) {
      plan.reason = "no reachable count exit";
      return Outcome::Unknown;
    }
    return Outcome::Closed;
  }
};
} // namespace

CountPlan minimizeCounts(const CountModel &model) {
  CountPlan plan;
  auto unknown = [&](std::string reason) {
    plan.reason = std::move(reason);
    plan.states.clear();
    return plan;
  };
  if (!model.reason.empty())
    return unknown(model.reason);
  bool copy = model.mode == "stable_copy";
  if (!model.blocks.contains(model.entry) || model.holds > 1 ||
      !(model.mode == "isolated" ||
        ((model.mode == "protected" || copy) && model.holds)))
    return unknown("invalid counter precondition or entry");
  Sites sites, uses;
  unsigned acquisitions = 0;
  for (const auto &[_, block] : model.blocks) {
    for (auto dst : block.successors)
      if (!model.blocks.contains(dst))
        return unknown("missing count successor");
    for (const auto &e : block.events) {
      if (e.kind == "acquire" || e.kind == "release") {
        acquisitions += e.kind == "acquire";
        if (e.location.empty() || !sites.insert(e.location).second)
          return unknown("ambiguous count operation site");
      } else
        uses.insert(e.location);
    }
  }
  for (const auto &site : uses)
    if (sites.contains(site))
      return unknown("overlapping operation sites");
  if (copy && (acquisitions != 1 || sites.size() < 2 || uses.empty()))
    return unknown("expected one copy, at least one release and a use");
  Replay replay{model, plan};
  const auto baseline = replay.run({});
  if (baseline != Outcome::Closed) {
    if (baseline == Outcome::Rejected)
      plan.status = "INVALID";
    plan.states.clear();
    return plan;
  }
  // An operation on no modeled path cannot justify an edit.
  Sites reachable;
  for (const auto &state : plan.states)
    for (const auto &e : model.blocks.at(state.block).events)
      if (sites.contains(e.location))
        reachable.insert(e.location);
  if (copy) {
    Sites visited;
    for (const auto &s : plan.states)
      for (const auto &e : model.blocks.at(s.block).events)
        if (e.kind == "use")
          visited.insert(e.location);
    if (reachable != sites || visited != uses)
      return unknown("unreached copy operation or use");
  }
  if (reachable.empty())
    return unknown("no reachable intrusive operations");
  auto trial = [&](const Sites &remove) {
    auto result = replay.run(remove);
    if (result == Outcome::Closed) {
      plan.status = "CHECKED";
      plan.remove = remove;
    }
    return result;
  };
  if (trial(reachable) != Outcome::Rejected)
    return plan;
  if (copy)
    return unknown("local copy removal failed");
  if (reachable.size() > 14)
    return unknown("more than 14 interdependent count sites");
  // Descending cardinality minimizes retained static statements. Releases
  // on different branches need not have the same location or multiplicity.
  std::vector<std::string> names(reachable.begin(), reachable.end());
  for (unsigned n = names.size() - 1; n > 0; --n)
    for (unsigned mask = 1; mask < (1u << names.size()); ++mask) {
      if (unsigned(std::popcount(mask)) != n)
        continue;
      Sites remove;
      for (unsigned i = 0; i < names.size(); ++i)
        if (mask & (1u << i))
          remove.insert(names[i]);
      if (trial(remove) != Outcome::Rejected)
        return plan;
    }
  plan.status = "KEEP";
  plan.states.clear();
  plan.witness.clear();
  plan.reason = "no nonempty joint edit preserves every modeled prefix";
  return plan;
}
} // namespace lifegraph::core
