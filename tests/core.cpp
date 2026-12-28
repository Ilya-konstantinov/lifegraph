#include "lifegraph/core/analysis.hpp"
#include "lifegraph/core/link.hpp"
#include <algorithm>
#include <bit>
#include <cassert>
#include <stdexcept>
using namespace lifegraph::core;

// Enumerate the live copies at the join point independently on each arm.
// For all nonempty subsets of four aliases, compare the synthesized plan
// with all sixteen possible source edits. An unowned arm is a separate
// negative test: the other arm must never mask its failed access.
static void joinOracle() {
  for (unsigned left = 0; left < 16; ++left) {
    for (unsigned right = 0; right < 16; ++right) {
      Function f;
      f.id = f.name = "join";
      f.slots["base"] = {"base", Kind::Shared};
      f.slots["view"] = {"view", Kind::Raw};
      auto &start = f.blocks[0];
      start.instructions = {{"1", Allocate{"base"}},
                            {"2", Borrow{"view", "base"}}};
      start.successors = {1, 2};
      for (unsigned i = 0; i < 4; ++i) {
        auto slot = std::to_string(i);
        f.slots[slot] = {slot, Kind::Shared};
        start.instructions.push_back({slot, Acquire{slot, "base"}});
        if (!(left & (1u << i)))
          f.blocks[1].instructions.push_back({"left", Release{slot}});
        if (!(right & (1u << i)))
          f.blocks[2].instructions.push_back({"right", Release{slot}});
      }
      for (auto b : {1u, 2u}) {
        f.blocks[b].instructions.push_back({"end", Release{"base"}});
        f.blocks[b].successors = {3};
      }
      f.blocks[3].instructions = {{"use", Access{"view"}}};
      const auto r = analyze(lifegraph::core::link({f}));
      const auto &entry = r.findings.at(f.id);
      if (!left || !right) {
        assert(entry.status ==
               ((left || right) ? Status::Maybe : Status::Invalid));
        assert(!r.replayed && r.selection.borrowed.empty());
        continue;
      }
      assert(r.replayed && entry.status == Status::Live);
      assert(entry.merged == (left == right ? 1u : 0u));
      int optimum = 5;
      for (unsigned kept = 0; kept < 16; ++kept)
        if ((left & kept) && (right & kept))
          optimum = std::min(optimum, std::popcount(kept));
      assert(static_cast<int>(r.selection.kept.size()) == optimum);
      unsigned actual = 0;
      for (auto &site : r.selection.kept)
        actual |= 1u << (site.back() - '0');
      assert((left & actual) && (right & actual));
    }
  }
}

int main() {
  joinOracle();
  Function fn;
  fn.id = fn.name = "entry";
  for (auto s : {"a", "b", "c"})
    fn.slots[s] = {s, Kind::Shared};
  fn.blocks[0].instructions = {
      {"1", Allocate{"a"}}, {"2", Acquire{"b", "a"}}, {"3", Acquire{"c", "a"}},
      {"4", Release{"a"}},  {"5", Access{"b"}},       {"6", Access{"c"}}};
  auto p = lifegraph::core::link({fn, fn});
  assert(p.functions.size() == 1);
  auto r = analyze(p);
  assert(r.replayed && r.selection.borrowed.size() == 1 &&
         r.selection.kept.size() == 1);
  auto broken = fn;
  broken.blocks[0].instructions.push_back({"7", Access{"undeclared"}});
  try {
    lifegraph::core::link({broken});
    assert(false);
  } catch (const std::invalid_argument &) {
  }
  fn.blocks[0].successors = {0};
  auto u = analyze(lifegraph::core::link({fn}));
  assert(!u.replayed && u.findings.at(fn.id).status == Status::Unknown);
  try {
    lifegraph::core::link({fn, p.functions.at(fn.id)});
    assert(false);
  } catch (const std::invalid_argument &) {
  }
}
