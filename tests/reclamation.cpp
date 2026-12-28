#include "lifegraph/graph/reclamation.hpp"
#include <cassert>
#include <stdexcept>
using namespace lifegraph::graph;

static Edge link(std::string from, std::string to,
                 Relation rel = Relation::Shared) {
  return {from, to, "field", "line", rel};
}

static void exhaustive() {
  // Independent synchronous reference: on each tick keep only the targets
  // with at least one source still present at the previous tick.
  Snapshot s;
  s.objects = {"a", "b", "c"};
  for (unsigned mask = 0; mask < 512; ++mask) {
    s.edges.clear();
    for (unsigned i = 0; i < 9; ++i)
      if (mask & (1u << i))
        s.edges.push_back(link(s.objects[i / 3], s.objects[i % 3]));
    for (unsigned owners = 0; owners < 8; ++owners) {
      s.owners.clear();
      for (unsigned i = 0; i < 3; ++i)
        if (owners & (1u << i))
          s.owners.push_back(s.objects[i]);
      s.roots = s.owners;
      auto r = reclaim(s);
      auto before = evaluate(s);
      auto live = before.alive;
      Groups expected;
      while (true) {
        Nodes next;
        for (const auto &e : s.edges)
          if (live.contains(e.source))
            next.insert(e.target);
        if (next == live)
          break;
        Nodes gone = live;
        for (const auto &v : next)
          gone.erase(v);
        expected.push_back(gone);
        live = next;
      }
      assert(r.layers == expected && r.remainder == live);
      assert(r.depth == expected.size());
      if (live.empty()) {
        assert(r.verified);
        assert(r.strategy ==
               (before.alive.empty() ? "empty" : "parallel_layers"));
      } else if (before.retained.empty()) {
        assert(!r.verified && r.strategy == "blocked");
      } else {
        assert(r.verified && r.strategy == "deferred_group");
        assert(r.reclaimed == before.retained);
        assert(!r.cuts.empty());
      }
    }
  }
}

int main() {
  exhaustive();
  Snapshot s;
  s.objects = {"root", "left", "right", "leaf", "dead"};
  s.owners = {"root", "root"};
  s.edges = {link("root", "left"),  link("root", "right"),
             link("left", "leaf"),  link("left", "leaf"),
             link("right", "leaf"), link("leaf", "root", Relation::Weak),
             link("dead", "leaf")};
  auto r = reclaim(s);
  assert(r.verified && r.depth == 3 && r.peakWidth == 2 &&
         r.strongReleases == 5);
  assert(r.layers == Groups({{"root"}, {"left", "right"}, {"leaf"}}));
  s.edges = {link("left", "right"), link("right", "left"),
             link("left", "right"), link("right", "leaf"),
             link("root", "root")};
  r = reclaim(s);
  assert(r.strategy == "deferred_group" && r.verified);
  assert(r.deferred == Nodes({"left", "right"}) && r.cuts.size() == 3);
  assert(r.reclaimed == Nodes({"left", "right", "leaf"}));
  assert(r.remainder.contains("root"));
  s.roots = {"leaf"};
  assert(reclaim(s).strategy == "blocked"); // losing a logically reachable tail
  s.roots.clear();
  s.edges[1].relation = Relation::Unique;
  assert(reclaim(s).strategy == "blocked");
  s.edges[1].relation = Relation::Shared;
  s.edges.push_back(link("root", "left", Relation::Borrow));
  assert(reclaim(s).strategy == "blocked");
  s.owners.push_back("missing");
  try {
    reclaim(s);
    assert(false);
  } catch (const std::invalid_argument &) {
  }
}
