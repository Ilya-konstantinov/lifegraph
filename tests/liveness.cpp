#include "lifegraph/core/liveness.hpp"

#include <cassert>
#include <iostream>

using namespace lifegraph::core;

// Forward path oracle for a single incoming slot. Search for a read without
// crossing a redefinition. Revisiting a block cannot yield a shorter witness.
static bool reachesRead(const Function &fn, BlockId start) {
  std::set<BlockId> seen;
  std::vector<BlockId> todo{start};
  while (!todo.empty()) {
    auto id = todo.back();
    todo.pop_back();
    if (!seen.insert(id).second)
      continue;
    const auto &block = fn.blocks.at(id);
    if (!block.instructions.empty()) {
      if (std::holds_alternative<Access>(block.instructions.front().op))
        return true;
      continue;
    }
    todo.insert(todo.end(), block.successors.begin(), block.successors.end());
  }
  return false;
}

static void graphs() {
  // All subsets of up to two outgoing edges per node on three vertices,
  // crossed with no operation, a read, or a kill at each vertex.
  for (unsigned edges = 0; edges < 343; ++edges) {
    for (unsigned ops = 0; ops < 27; ++ops) {
      auto mask = edges, code = ops;
      Function fn;
      fn.slots["p"] = {"p", Kind::Raw};
      for (BlockId id = 0; id < 3; ++id) {
        auto &block = fn.blocks[id];
        for (BlockId next = 0; next < 3; ++next)
          if ((mask % 7) & (1u << next))
            block.successors.push_back(next);
        if (code % 3 == 1)
          block.instructions.push_back({"read", Access{"p"}});
        if (code % 3 == 2)
          block.instructions.push_back({"kill", Release{"p"}});
        mask /= 7;
        code /= 3;
      }
      const auto live = liveIn(fn);
      assert(live.size() == 3);
      for (BlockId id = 0; id < 3; ++id)
        assert(live.at(id).contains("p") == reachesRead(fn, id));
    }
  }
}

// Independent oracle: a pair is distinguishable iff synchronized traversal
// can reach a mismatching test, instruction site or successor count.
static bool distinguish(const Function &f, BlockId x, BlockId y) {
  std::set<std::pair<BlockId, BlockId>> seen;
  std::vector<std::pair<BlockId, BlockId>> todo{{x, y}};
  while (!todo.empty()) {
    auto [i, j] = todo.back();
    todo.pop_back();
    if (i == j || !seen.emplace(i, j).second)
      continue;
    const auto &a = f.blocks.at(i), &b = f.blocks.at(j);
    if (!a.instructions.empty() || !b.instructions.empty() ||
        a.condition != b.condition ||
        a.successors.size() != b.successors.size())
      return true;
    for (unsigned k = 0; k < a.successors.size(); ++k)
      todo.emplace_back(a.successors[k], b.successors[k]);
  }
  return false;
}

static void orderedGraphs() {
  for (unsigned graph = 0; graph < 729; ++graph)
    for (unsigned labels = 0; labels < 8; ++labels) {
      auto code = graph;
      Function f;
      for (BlockId i = 0; i < 3; ++i) {
        auto &b = f.blocks[i];
        b.successors = {code % 3, code / 3 % 3};
        code /= 9;
        if (labels & (1u << i))
          b.condition = "p";
      }
      const auto classes = controlClasses(f);
      for (BlockId i = 0; i < 3; ++i)
        for (BlockId j = i + 1; j < 3; ++j)
          assert((classes.at(i) != classes.at(j)) == distinguish(f, i, j));
    }
  Function f;
  f.blocks[0].instructions =
      f.blocks[1].instructions = {{"same", Allocate{"a"}}};
  f.blocks[2].successors = {0};
  f.blocks[3].successors = {1};
  f.blocks[4].successors = {0};
  f.blocks[5] = {};
  auto c = controlClasses(f);
  assert(c.at(2) != c.at(3) && c.at(2) == c.at(4) && c.at(2) != c.at(5));
}

int main() {
  orderedGraphs();
  graphs();
  Function f;
  for (auto id : {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l"})
    f.slots[id] = {id, Kind::Raw};
  f.entry = 10;
  f.slots["b"].kind = f.slots["c"].kind = Kind::Shared;
  f.slots["e"].kind = f.slots["f"].kind = Kind::Unique;
  f.blocks[10].instructions = {{"", Allocate{"a"}},
                               {"", Access{"a"}},
                               {"", Acquire{"b", "c"}},
                               {"", Borrow{"d", "b"}},
                               {"", Transfer{"e", "f"}},
                               {"", Destroy{"g"}},
                               {"", Call{"h", "external", {"i", "", "h"}}},
                               {"", Return{"j"}},
                               {"", Release{"k"}}};
  f.blocks[10].condition = "l";
  f.blocks[10].successors = {20, 30};
  f.blocks[20].instructions = {{"", UnknownEffect{"opaque"}}};
  f.blocks[30].instructions = {{"", Return{""}}};
  auto live = liveIn(f);
  assert(live.at(10) == std::set<Slot>({"c", "f", "g", "h", "i", "j", "l"}));
  assert(live.at(20).size() == f.slots.size());
  assert(live.at(30).empty());
  std::cout << "Live slots matched 9261 graphs and operation checks\n";
}
