#include "lifegraph/core/placement.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <limits>
#include <random>

using namespace lifegraph::core;

namespace {
void exhaustiveOffsets() {
  std::mt19937 rng(30818);
  for (unsigned test = 0; test < 2000; ++test) {
    Layouts objects;
    Conflicts conflicts;
    const auto n = 1 + rng() % 12;
    for (unsigned i = 0; i < n; ++i) {
      const std::string id(1, 'a' + i);
      for (const auto &[other, _] : objects)
        if (rng() % 2)
          conflicts.emplace(other, id);
      objects[id] = {1 + rng() % 14, 1u << (rng() % 5)};
    }
    auto plan = place(objects, conflicts);
    assert(verifyPlacement(objects, conflicts, plan));
    // Independently enumerate each starting byte, testing all occupied bytes.
    std::map<std::uint64_t, std::set<std::string>> occupied;
    std::uint64_t baseline = 0;
    for (const auto &[id, l] : objects) {
      while (baseline % l.alignment)
        ++baseline;
      baseline += l.size;
      for (std::uint64_t start = 0;; ++start) {
        if (start % l.alignment)
          continue;
        bool free = true;
        for (auto byte = start; byte < start + l.size; ++byte)
          for (const auto &other : occupied[byte])
            if (conflicts.contains({other, id}))
              free = false;
        if (!free)
          continue;
        assert(plan.offsets.at(id) == start);
        for (auto byte = start; byte < start + l.size; ++byte)
          occupied[byte].insert(id);
        break;
      }
    }
    assert(plan.baseline == baseline);
  }
}

void malformed() {
  const Layouts layouts{{"a", {6, 1}}, {"b", {4, 4}}, {"c", {7, 1}}};
  const Conflicts edges{{"a", "b"}};
  auto good = place(layouts, edges);
  assert(good.checked && good.offsets.at("b") == 8 &&
         good.offsets.at("c") == 0);
  assert(good.bytes == 12 && good.baseline == 19);
  auto bad = good;
  bad.offsets["a"] = 3;
  assert(!verifyPlacement(layouts, edges, bad));
  bad = good;
  bad.offsets["b"] = 7;
  assert(!verifyPlacement(layouts, edges, bad));
  bad = good;
  ++bad.baseline;
  assert(!verifyPlacement(layouts, edges, bad));
  bad = good;
  ++bad.bytes;
  assert(!verifyPlacement(layouts, edges, bad));
  bad = good;
  bad.offsets.erase("c");
  assert(!verifyPlacement(layouts, edges, bad));
  bad = good;
  bad.offsets["d"] = 0;
  assert(!verifyPlacement(layouts, edges, bad));
  bad = good;
  bad.checked = false;
  assert(!verifyPlacement(layouts, edges, bad));
  assert(!place(layouts, {{"a", "a"}}).checked);
  assert(!place(layouts, {{"b", "a"}}).checked);
  assert(!place(layouts, {{"a", "d"}}).checked);
  assert(!place({{"", {1, 1}}}, {}).checked);
  assert(!place({{"x", {0, 1}}}, {}).checked);
  assert(!place({{"x", {1, 0}}}, {}).checked);
  assert(!place({{"x", {1, 3}}}, {}).checked);
  assert(place({}, {}).checked);
  constexpr auto limit = std::numeric_limits<std::uint64_t>::max();
  assert(place({{"a", {limit, 1}}}, {}).bytes == limit);
  assert(!place({{"a", {limit, 1}}, {"b", {1, 1}}}, {}).checked);
  assert(!place({{"a", {limit - 1, 1}}, {"b", {1, 4}}}, {}).checked);
  bad = good;
  bad.offsets["c"] = limit;
  assert(!verifyPlacement(layouts, edges, bad));
}
} // namespace
int main() {
  malformed();
  exhaustiveOffsets();
  std::cout << "Placement: 2000 byte-oracle cases, witness mutations and "
               "arithmetic bounds OK\n";
}
