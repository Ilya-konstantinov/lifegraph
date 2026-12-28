#include "lifegraph/graph/rewrite.hpp"
#include <cassert>
#include <stdexcept>
using namespace lifegraph::graph;
int main() {
  // Independent oracle: transitive closure of all three-object digraphs.
  std::vector<std::string> ids{"a", "b", "c"};
  for (unsigned mask = 0; mask < 512; ++mask) {
    Snapshot s;
    s.objects = ids;
    bool reach[3][3]{};
    for (int i = 0; i < 3; i++)
      for (int j = 0; j < 3; j++)
        if (mask & (1 << (3 * i + j))) {
          s.edges.push_back(
              {ids[i], ids[j], "next", "field", Relation::Shared});
          reach[i][j] = true;
        }
    for (int k = 0; k < 3; k++)
      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          reach[i][j] |= reach[i][k] && reach[k][j];
    for (int owners = 0; owners < 8; owners++) {
      s.owners.clear();
      for (int i = 0; i < 3; i++)
        if (owners & (1 << i))
          s.owners.push_back(ids[i]);
      s.roots = s.owners;
      auto result = evaluate(s);
      for (int i = 0; i < 3; i++) {
        bool logical = false, cycle = false, member = false;
        for (int j = 0; j < 3; j++) {
          logical |= (owners & (1 << j)) && (i == j || reach[j][i]);
          cycle |= reach[j][j] && reach[j][i];
        }
        for (const auto &g : result.cycles)
          if (g.contains(ids[i])) {
            member = true;
            for (int j = 0; j < 3; j++)
              assert(g.contains(ids[j]) == (reach[i][j] && reach[j][i]));
          }
        assert(member == reach[i][i]);
        assert(result.alive.contains(ids[i]) == (logical || cycle));
        assert(result.reachable.contains(ids[i]) == logical);
        assert(result.retained.contains(ids[i]) == (cycle && !logical));
        assert(result.survivors.contains(ids[i]) == cycle);
      }
    }
  }
  Snapshot s{"f",
             "file",
             ids,
             {{"a", "b", "child", "1", Relation::Shared},
              {"b", "a", "parent", "2", Relation::Shared},
              {"b", "c", "child", "1", Relation::Shared}},
             {"a"},
             {"a"}};
  auto p = propose(s, evaluate(s));
  assert(p.action == Proposal::Action::Weaken && p.fields == Nodes{"2"});
  s.owners.clear();
  assert(propose(s, evaluate(s)).action == Proposal::Action::Centralize);
  s.edges[1].relation = Relation::Borrow;
  auto schema = topology(s.edges);
  assert(schema.pointerCycles.size() == 1 && schema.ownershipCycles.empty());
  s.owners = {"a"};
  s.roots = {"b"};
  assert(evaluate(s).reachable.size() == 3);
  s.roots = {"c"};
  assert(evaluate(s).retained == Nodes({"a", "b"}));
  s.roots = {"unknown"};
  try {
    evaluate(s);
    assert(false);
  } catch (const std::invalid_argument &) {
  }
}
