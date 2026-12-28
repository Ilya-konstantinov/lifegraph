#include "lifegraph/graph/retention.hpp"
#include <algorithm>
#include <bit>
#include <cassert>
#include <iostream>

using namespace lifegraph::graph;

namespace {
// Independent finite oracle: start fully alive and remove unsupported
// vertices until stable. Recompute support for every external root subset.
unsigned remaining(unsigned graph, unsigned roots) {
  unsigned old = 7;
  for (;;) {
    unsigned next = roots;
    for (unsigned v = 0; v < 3; ++v)
      if (old & (1u << v))
        next |= (graph >> (3 * v)) & 7;
    if (next == old)
      return old;
    old = next;
  }
}
void exhaustive() {
  for (unsigned bits = 0; bits < 512; ++bits) {
    for (unsigned u = 0; u < 3; ++u)
      for (unsigned v = 0; v < 3; ++v) {
        Snapshot s;
        s.objects = s.owners = {"a", "b", "c"};
        for (unsigned i = 0; i < 9; ++i)
          if (bits & (1u << i))
            s.edges.push_back({s.objects[i / 3], s.objects[i % 3], "fixed",
                               "fixed", Relation::Shared});
        s.edges.push_back({s.objects[u], s.objects[v], "link", "candidate",
                           Relation::Shared});
        unsigned best = 8;
        for (unsigned held = 0; held < 8; ++held) {
          auto after = remaining(bits, held);
          if ((after & (1u << u)) && !(after & (1u << v)))
            best = std::min(best, unsigned(std::popcount(held)));
        }
        auto result = checkRetention(s, {"candidate"}, Relation::Borrow);
        auto &link = result.fields.at("candidate");
        assert(link.instances == 1 &&
               result.strongBefore == result.strongAfter + 1);
        assert(bool(link.witness) == (best != 8));
        if (link.witness) {
          auto &w = *link.witness;
          assert(w.held.size() == best && w.alive.contains(s.objects[u]) &&
                 !w.alive.contains(s.objects[v]));
          unsigned oracle = remaining(bits, best ? (1u << u) : 0);
          for (unsigned i = 0; i < 3; ++i)
            assert(w.alive.contains(s.objects[i]) == bool(oracle & (1u << i)));
        }
      }
  }
}
} // namespace
int main() {
  exhaustive();
  Snapshot list;
  list.objects = {"a", "b", "c"};
  list.owners = {"a"};
  list.edges = {{"a", "b", "next", "forward", Relation::Shared},
                {"b", "c", "next", "forward", Relation::Shared},
                {"b", "a", "prev", "back", Relation::Shared},
                {"c", "b", "prev", "back", Relation::Shared}};
  auto result = checkRetention(list, {"back", "missing"}, Relation::Weak);
  assert(result.aliveBefore == result.aliveAfter && result.survivors.empty());
  assert(result.fields.at("missing").instances == 0);
  auto &back = result.fields.at("back");
  assert(back.instances == 2 && back.witness &&
         back.witness->held == Nodes{"c"});
  assert(back.witness->alive == Nodes{"c"} && back.witness->edge.target == "b");
  std::cout
      << "External owner sensitivity matched all 4,608 labeled link cases\n";
}
