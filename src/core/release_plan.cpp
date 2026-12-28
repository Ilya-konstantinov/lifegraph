#include "release_plan.hpp"
#include "execution.hpp"
#include <algorithm>
#include <deque>
#include <tuple>

namespace lifegraph::core {
namespace {
using Json = nlohmann::json;
using Orders = std::set<MemberOrder>;
using Schedule = std::map<MemberOrder, MemberOrder>;
using Runs = std::map<std::string, detail::Run>;

bool succeeded(Status status) {
  return status == Status::Live || status == Status::Conditional;
}
bool violated(Status status) {
  return status == Status::Invalid || status == Status::Maybe;
}
std::vector<std::string> ids(const MemberOrder &order) {
  std::vector<std::string> result;
  for (const auto &[id, _] : order)
    result.push_back(id);
  return result;
}
Json edits(const Schedule &schedule) {
  Json rows = Json::array();
  for (const auto &[before, after] : schedule)
    if (before != after)
      rows.push_back({{"old", ids(before)}, {"release", ids(after)}});
  return rows;
}

// Reordering may permute the observations in a previously valid entry.
// Reject changing their identities, multiplicity, or the outgoing heap.
auto events(const Finding &f) {
  std::multiset<std::tuple<std::string, std::string, std::string, bool>> log;
  for (const auto &event : f.observations)
    log.emplace(event.location, event.action, event.object, event.live);
  return log;
}
bool compatible(const detail::Run &before, const detail::Run &after) {
  const auto &a = before.finding, &b = after.finding;
  if (!succeeded(b.status))
    return false;
  if (violated(a.status))
    return true;
  return a.status == b.status && a.paths == b.paths &&
         a.outcomes == b.outcomes && a.pointsTo == b.pointsTo &&
         a.controls == b.controls && a.fieldsUsed == b.fieldsUsed &&
         a.inputFields == b.inputFields && events(a) == events(b) &&
         before.returns == after.returns && before.consumed == after.consumed;
}

struct Search {
  const Program &program;
  Runs original;
  Json failures = Json::array();
  std::size_t replays = 0;
  bool replay(const Sites &entries, const Schedule &trial,
              Json *confirm = nullptr) {
    detail::Policy policy;
    policy.releaseOrders = trial;
    for (const auto &id : entries) {
      auto after =
          detail::execute(program, program.functions.at(id), {}, {}, policy);
      ++replays;
      const auto &before = original.at(id);
      if (!compatible(before, after)) {
        if (failures.size() < 16)
          failures.push_back(
              {{"entry", id},
               {"orders", edits(trial)},
               {"reason", succeeded(after.finding.status)
                              ? "previous successful observations changed"
                              : after.finding.reason}});
        return false;
      }
      if (confirm)
        confirm->push_back(
            {{"entry", id},
             {"was_failing", violated(before.finding.status)},
             {"before", before.finding.reason},
             {"paths", after.finding.paths},
             {"after",
              after.finding.status == Status::Live ? "LIVE" : "CONDITIONAL"}});
    }
    return true;
  }

  // Breadth first search in adjacent swaps. The first accepted schedule
  // minimizes swaps among the explored permutations of this component.
  Schedule solve(const Sites &entries, const Orders &group, Json &row) {
    std::size_t cells = 0, steps = 0;
    Schedule initial;
    for (const auto &order : group) {
      cells += order.size();
      initial.emplace(order, order);
    }
    if (cells > 12 || entries.size() > 64) {
      row["reason"] = "release component size budget";
      return {};
    }
    for (const auto &id : entries) {
      if (!original.contains(id))
        original.emplace(
            id, detail::execute(program, program.functions.at(id), {}, {}));
      steps += original.at(id).timeline.size() + 1;
    }
    const auto limit =
        std::min<std::size_t>(256, 100000 / std::max<std::size_t>(1, steps));
    std::set<Schedule> seen{initial};
    std::deque<std::pair<Schedule, unsigned>> queue{{initial, 0}};
    std::size_t tries = 0;
    while (!queue.empty() && tries < limit) {
      auto [current, distance] = std::move(queue.front());
      queue.pop_front();
      for (auto &[_, order] : current) {
        for (std::size_t i = 1; i < order.size(); ++i) {
          std::swap(order[i - 1], order[i]);
          if (seen.insert(current).second) {
            row["trials"] = ++tries;
            if (replay(entries, current)) {
              row["swaps"] = distance + 1;
              row["reason"] = "passed release replay";
              row["orders"] = edits(current);
              return current;
            }
            if (tries >= limit) {
              row["reason"] = "release search budget";
              return {};
            }
            queue.emplace_back(current, distance + 1);
          }
          std::swap(order[i - 1], order[i]);
        }
      }
    }
    row["reason"] =
        limit ? "no compatible release permutation" : "release replay budget";
    return {};
  }
};
} // namespace

Json releasePlan(const Program &p, const Result &result) {
  Orders remaining;
  for (const auto &[_, f] : result.findings)
    if (violated(f.status))
      remaining.insert(f.releaseOrders.begin(), f.releaseOrders.end());
  std::map<MemberOrder, Sites> uses;
  Sites excluded;
  for (const auto &[id, f] : result.findings) {
    for (const auto &order : f.releaseOrders) {
      if (!remaining.contains(order))
        continue;
      if (f.status == Status::Unknown)
        excluded.insert(id);
      else
        uses[order].insert(id);
    }
  }

  Search search{p, {}};
  Json components = Json::array(), checks = Json::array();
  Sites accepted;
  Schedule combined;
  while (!remaining.empty()) {
    Orders group, todo{*remaining.begin()};
    Sites entries;
    while (!todo.empty()) {
      auto order = todo.extract(todo.begin()).value();
      if (!remaining.erase(order))
        continue;
      group.insert(order);
      for (const auto &id : uses.at(order))
        if (entries.insert(id).second)
          for (const auto &other : result.findings.at(id).releaseOrders)
            if (remaining.contains(other))
              todo.insert(other);
    }
    Json row = {{"entries", entries}, {"orders", Json::array()}, {"trials", 0}};
    auto solution = search.solve(entries, group, row);
    components.push_back(std::move(row));
    if (!solution.empty()) {
      combined.insert(solution.begin(), solution.end());
      accepted.insert(entries.begin(), entries.end());
    }
  }
  std::string status = components.empty() ? "NONE" : "UNKNOWN";
  std::string reason =
      "No compatible release order found for the modeled failures";
  if (!combined.empty()) {
    if (search.replay(accepted, combined, &checks)) {
      status = "REVIEW";
      reason = "Release in this order at cleanup. Review destructor side "
               "effects, synchronization and external callers.";
    } else {
      reason = "Combined release order failed replay";
      combined.clear();
      checks.clear();
    }
  }
  return {{"status", status},
          {"reason", reason},
          {"orders", edits(combined)},
          {"scope", "modeled automatic member releases only"},
          {"checks", std::move(checks)},
          {"excluded", excluded},
          {"replays", search.replays},
          {"components", std::move(components)},
          {"rejected", std::move(search.failures)}};
}
} // namespace lifegraph::core
