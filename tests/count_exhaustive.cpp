#include "lifegraph/core/count_analysis.hpp"
#include <algorithm>
#include <bit>
#include <iostream>
#include <optional>
#include <stdexcept>

using namespace lifegraph::core;

namespace {
// Static site numbers are word positions. A path can visit a site repeatedly.
using Path = std::vector<unsigned>;
using Trace = std::vector<int>;

// Evaluate one sequence in isolation by signed prefix sums. The delta above
// external holds cannot go negative. A final release must be the last event.
// The original trace is checked first, so skipped sites after death cannot
// conceal a legal continuation of the original.
std::optional<Trace> trace(const std::string &word, const Path &path, int holds,
                           unsigned removed) {
  Trace counts;
  int local = 0;
  for (auto i : path) {
    if (!(removed & (1u << i))) {
      local += (word[i] == 'A') - (word[i] == 'R');
      if (local < 0 || (word[i] == 'U' && !holds && !local))
        return {};
      if (word[i] == 'R' && !holds && !local && counts.size() + 1 < path.size())
        return {};
    }
    counts.push_back(holds + local);
  }
  if (local)
    return {};
  return counts;
}

struct Stats {
  unsigned total = 0, checked = 0, keep = 0, invalid = 0, unknown = 0, ties = 0;
  void print(const char *shape) const {
    std::cout << shape << ": " << total << " cases, CHECKED " << checked << " ("
              << ties << " tied optima), KEEP " << keep << ", INVALID "
              << invalid << ", UNKNOWN " << unknown << '\n';
  }
};

struct Fixture {
  const std::string &word;
  CountModel model;
  std::vector<Path> paths;

  void block(BlockId id, unsigned first, unsigned end,
             std::vector<BlockId> successors) {
    auto &b = model.blocks[id];
    b.successors = std::move(successors);
    for (unsigned i = first; i < end; ++i) {
      auto op = word[i] == 'A' ? "acquire" : word[i] == 'R' ? "release" : "use";
      b.events.push_back({op, std::to_string(i)});
    }
  }

  void check(Stats &stats) {
    model.resource = "Item";
    // A disconnected pair must not contribute to any recommendation.
    model.blocks[99].events = {{"acquire", "unreachable-a"},
                               {"release", "unreachable-r"}};
    for (unsigned contract = 0; contract < 3; ++contract) {
      model.mode = contract == 2 ? "protected" : "isolated";
      model.holds = contract != 0;
      compare(stats);
    }
  }

  void compare(Stats &stats) const {
    const auto plan = minimizeCounts(model);
    auto require = [&](bool ok, const std::string &reason) {
      if (ok)
        return;
      std::cerr << "word=" << word << " " << model.mode
                << " holds=" << model.holds << " paths:";
      for (const auto &path : paths) {
        std::cerr << " [";
        for (auto i : path)
          std::cerr << i;
        std::cerr << "]";
      }
      std::cerr << " status=" << plan.status << " remove:";
      for (const auto &site : plan.remove)
        std::cerr << " " << site;
      std::cerr << '\n';
      throw std::runtime_error(reason);
    };
    ++stats.total;
    std::vector<Trace> originals;
    for (const auto &path : paths) {
      auto counts = trace(word, path, model.holds, 0);
      if (!counts) {
        require(plan.status == "INVALID" && plan.remove.empty(),
                "invalid original");
        ++stats.invalid;
        return;
      }
      originals.push_back(*counts);
    }

    unsigned editable = 0;
    for (unsigned i = 0; i < word.size(); ++i)
      if (word[i] != 'U')
        editable |= 1u << i;
    if (!editable) {
      require(plan.status == "UNKNOWN" && plan.remove.empty(),
              "no reachable operations");
      ++stats.unknown;
      return;
    }

    auto preserves = [&](unsigned mask) {
      for (unsigned p = 0; p < paths.size(); ++p) {
        auto after = trace(word, paths[p], model.holds, mask);
        if (!after || !std::equal(after->begin(), after->end(),
                                  originals[p].begin(), [](int a, int b) {
                                    return a <= b && (a > 0) == (b > 0);
                                  }))
          return false;
      }
      return true;
    };
    // Visit every static subset, keeping all equal-size optima. In particular
    // both branches must accept the same edit of shared prefixes and suffixes.
    std::vector<unsigned> best{0};
    for (unsigned mask = 1; mask <= editable; ++mask) {
      if ((mask & ~editable) || !preserves(mask))
        continue;
      auto size = std::popcount(mask), max = std::popcount(best.front());
      if (size > max)
        best.clear();
      if (size >= max)
        best.push_back(mask);
    }
    if (!best.front()) {
      require(plan.status == "KEEP" && plan.remove.empty(),
              "no valid nonempty edit");
      ++stats.keep;
      return;
    }
    unsigned actual = 0;
    for (unsigned i = 0; i < word.size(); ++i)
      if (plan.remove.contains(std::to_string(i)))
        actual |= 1u << i;
    require(plan.status == "CHECKED" &&
                static_cast<std::size_t>(std::popcount(actual)) ==
                    plan.remove.size() &&
                std::find(best.begin(), best.end(), actual) != best.end(),
            "recommendation is missing, invalid or suboptimal");
    ++stats.checked;
    stats.ties += best.size() > 1;
  }
};

Stats linear, diamond, loop;

void graphs(const std::string &word) {
  unsigned n = word.size();
  Path all;
  for (unsigned i = 0; i < n; ++i)
    all.push_back(i);
  Fixture straight{word, {}, {all}};
  straight.block(0, 0, n, {});
  straight.check(linear);

  for (unsigned a = 0; a < n; ++a) {
    for (unsigned b = a + 1; b <= n; ++b) {
      // For a single repeatable body, agreement at the exits after zero and
      // one iteration forces zero net change per iteration in each version.
      // Two iterations also expose a final release followed by re-entry.
      Path zero = all, twice = all;
      zero.erase(zero.begin() + a, zero.begin() + b);
      twice.insert(twice.begin() + b, all.begin() + a, all.begin() + b);
      Fixture repeat{word, {}, {zero, all, twice}};
      repeat.block(0, 0, a, {1, 2});
      repeat.block(1, a, b, {1, 2});
      repeat.block(2, b, n, {});
      repeat.check(loop);

      for (unsigned c = b + 1; c <= n; ++c) {
        Path left = all, right = all;
        left.erase(left.begin() + b, left.begin() + c);
        right.erase(right.begin() + a, right.begin() + b);
        Fixture branch{word, {}, {left, right}};
        branch.block(0, 0, a, {1, 2});
        branch.block(1, a, b, {3});
        branch.block(2, b, c, {3});
        branch.block(3, c, n, {});
        branch.check(diamond);
      }
    }
  }
}

void words(const std::string &word) {
  graphs(word);
  if (word.size() < 6)
    for (char event : {'A', 'R', 'U'})
      words(word + event);
}
} // namespace

int main() {
  words("");
  linear.print("Linear");
  diamond.print("Diamond");
  loop.print("Loop");
}
