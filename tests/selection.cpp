#include "lifegraph/core/selection.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <iostream>
#include <random>
#include <vector>

using namespace lifegraph::core;

namespace {
Sites subset(unsigned mask) {
  Sites out;
  while (mask) {
    out.insert("site:" + std::to_string(std::countr_zero(mask)));
    mask &= mask - 1;
  }
  return out;
}

// Enumerate all possible retained sets, using bit masks rather than the
// constraint representation or branch bounds in the production search.
void oracle() {
  std::mt19937 rng(81513);
  for (int test = 0; test < 2000; ++test) {
    const unsigned size = 1 + rng() % 11;
    const unsigned full = (1u << size) - 1;
    const auto sites = subset(full);
    std::vector<unsigned> masks(rng() % 20);
    Constraints rows;
    for (auto &mask : masks) {
      mask = 1 + rng() % full;
      rows.insert(subset(mask));
    }
    int optimum = size;
    for (unsigned kept = 0; kept <= full; ++kept) {
      if (std::all_of(masks.begin(), masks.end(),
                      [&](unsigned row) { return (kept & row) != 0; }))
        optimum = std::min(optimum, std::popcount(kept));
    }
    auto result = selectOwners(sites, rows);
    assert(result.optimal);
    assert(verifyOwners(sites, rows, result));
    assert(result.kept.size() == static_cast<std::size_t>(optimum));
  }
}

void verifier() {
  const Sites sites{"a", "b", "c"};
  const Constraints rows{{"a", "b"}, {"b", "c"}};
  const Selection valid{true, {"b"}, {"a", "c"}, 1};
  assert(verifyOwners(sites, rows, valid));
  assert(!verifyOwners(sites, rows, Selection{false, {"b"}, {"a", "c"}, 1}));
  assert(!verifyOwners(sites, rows, Selection{true, {"a"}, {"b", "c"}, 1}));
  assert(!verifyOwners(sites, rows, Selection{true, {"b"}, {"a", "b"}, 1}));
  assert(!verifyOwners(sites, rows, Selection{true, {"b"}, {"a", "x"}, 1}));
  assert(
      !verifyOwners(sites, rows, Selection{true, {"b"}, {"a", "c", "x"}, 1}));
  for (const Constraints &bad :
       {Constraints{{"b", "unknown"}}, Constraints{{}}}) {
    assert(!verifyOwners(sites, bad, valid));
    auto result = selectOwners(sites, bad);
    assert(!result.optimal && result.kept == sites && result.borrowed.empty());
  }
  assert(!selectOwners({""}, {}).optimal);
  assert(verifyOwners({}, {}, selectOwners({}, {})));
}

// A monolithic search would have to consider a product of tied solutions.
void disconnected() {
  Sites candidates{"unconstrained"};
  Constraints rows;
  for (int i = 0; i < 128; ++i) {
    auto root = std::to_string(i);
    auto a = root + "/a", b = root + "/b", c = root + "/c";
    candidates.insert({a, b, c});
    rows.insert({{a, b}, {a, c}, {b, c}});
  }
  auto result = selectOwners(candidates, rows);
  assert(verifyOwners(candidates, rows, result));
  assert(result.kept.size() == 256 &&
         result.borrowed.contains("unconstrained"));

  // An exhausted component cancels the entire plan, even solved components.
  for (int i = 0; i < 20; ++i) {
    auto x = "z" + std::to_string(i);
    candidates.insert(x);
    for (int j = 0; j < i; ++j)
      rows.insert({x, "z" + std::to_string(j)});
  }
  auto partial = selectOwners(candidates, rows);
  assert(!partial.optimal && partial.states == 50000);
  assert(partial.kept == candidates && partial.borrowed.empty());
}
} // namespace

int main() {
  oracle();
  verifier();
  disconnected();
  std::cout << "Owner selection: 2000 exhaustive comparisons, mutated "
               "witnesses, independent components and global budget OK\n";
}
