"""Independent reachability and permutation oracles for the project graph."""
import itertools
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'python'))
from lifegraph.project.graph import dot, graph, plan, reachable_records


def records_for(names, edges):
    records = {u: {'name': u, 'fields': []} for u in names}
    for i, (u, v, mode) in enumerate(edges):
        records[u]['fields'].append(dict(id=str(i), name=f'f{i}', target=v,
                                         mode=mode, type=v, location='a.hpp:3'))
    return records


names = ['A', 'B', 'C']
pairs = list(itertools.product(names, repeat=2))
for mask in range(1 << len(pairs)):
    before = [edge for i, edge in enumerate(pairs) if mask & (1 << i)]
    result = plan(names, before)
    preferred = next((list(p) for p in itertools.permutations(names[::-1])
                      if all(p.index(u) < p.index(v) for u, v in before)), [])
    assert result['order'] == preferred
    cycle = result['cycle']
    if preferred:
        assert not cycle
    else:
        assert len(cycle) >= 2 and cycle[0] == cycle[-1]
        assert all(pair in before for pair in zip(cycle, cycle[1:]))

    # Reference transitive closure is independent of SCC implementation.
    reach = set(before)
    for k in names:
        reach.update((u,v) for u,v in pairs if (u,k) in reach and (k,v) in reach)
    records = records_for(names, [])
    links = [{'from': u, 'to': v} for u, v in before]
    for root in names:
        expected_nodes = {root} | {v for u, v in reach if u == root}
        assert set(reachable_records(records, links, root)) == expected_nodes
    assert reachable_records(records, links, None) == records
    assert not reachable_records(records, links, 'missing')

    for selected in before:
        edges = [(u, v, 'shared_ptr' if (u, v) == selected else 'unique_ptr')
                 for u, v in before]
        u, v = selected
        expected = [[w for w in names if (u,w) in reach and (w,u) in reach]
                    ] if (v,u) in reach else []
        assert graph(records_for(names, edges))['cycles'] == expected

assert plan([], []) == {'order': [], 'cycle': []}
assert plan(names, [('A','C')]*2)['order'] == ['B','A','C']
for bad_names, bad_edges in [(['a','a'], []), (names, [('A','X')])]:
    try:
        plan(bad_names, bad_edges)
    except ValueError:
        pass
    else:
        raise AssertionError('invalid plan accepted')

records = records_for('ABCDEF', [
    ('B','A','value'), ('A','B','shared_ptr'), ('A','B','raw/ref'),
    ('B','C','shared_ptr'), ('C','B','weak_ptr'), ('C','C','shared_ptr'),
    ('D','D','unique_ptr'), ('D','E','shared_ptr'), ('E','D','raw/ref'),
    ('E','X','shared_ptr'), ('F','','value')])
records['A']['name'] = 'ns::A<"X">\\N\ntest-α'
records['B']['fields'][0]['location'] = 'a "file".hpp:3'
result = graph(records)
assert result['cycles'] == [['A','B'], ['C']]
assert len(result['edges']) == 9
output = dot(records, result)
assert output.count('subgraph cluster_cycle') == 2
assert r'\"X\"' in output and r'\\N\ntest-α' in output
assert output == dot(records, graph(dict(reversed(list(records.items())))))
if shutil.which('dot'):
    svg = subprocess.check_output(['dot', '-Tsvg'], input=output, text=True)
    assert '<svg' in svg

chain = list(map(str, range(3000)))
deep = records_for(chain, [(a,b,'value') for a,b in zip(chain, chain[1:])]
                   + [(chain[-1], chain[0], 'shared_ptr')])
assert graph(deep)['cycles'] == [sorted(chain)]
print('project graph: SCCs, orders, cycle witnesses, deep graph and DOT passed')

# Compare minimum inversion cost with independent enumeration of every order.
from lifegraph.project.index import optimize
vertices = list("abcd")
orders = list(itertools.permutations(vertices))
arcs = [e for e in itertools.permutations(vertices, 2)]
for mask in range(1 << len(arcs)):
    edges = [e for i,e in enumerate(arcs) if mask & (1 << i)]
    options = [o for o in orders if all(o.index(a)<o.index(b) for a,b in edges)]
    best = optimize(vertices,edges)
    if not options:
        assert best['cycle'] and not best['order']
    else:
        def cost(o):
            return sum(o.index(a)<o.index(b) for a,b in itertools.combinations(vertices,2))
        assert tuple(best['order']) in options
        assert best['optimal'] and cost(best['order']) == best['inversions'] == min(map(cost,options))
print('minimum reordering: 4096 graphs checked against all 24 permutations')
