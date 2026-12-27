"""Global cost, coupled alternatives, exactness and partial-search rejection."""
from itertools import permutations, product
from pathlib import Path
import random
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'python'))
from lifegraph.architecture.solver import solve


def valid(variants, order, base):
    chosen = {v['id'] for v in variants}
    for v in variants:
        if not set(v.get('requires', [])) <= chosen:
            return False
        if set(v.get('excludes', [])) & chosen:
            return False
    edges = list(base)
    for v in variants:
        edges.extend(v.get('before', []))
    pos = {node: i for i, node in enumerate(order)}
    return all(pos[a] < pos[b] for a, b in edges)


def brute(problem):
    # Independent exhaustive enumeration of assignments AND destruction orders.
    best = None
    base = problem.get('before', [])
    for variants in product(*problem['groups'].values()):
        cost = sum(v['cost'] for v in variants)
        if best is not None and cost >= best:
            continue
        if any(valid(variants, order, base) for order in permutations(problem['nodes'])):
            best = cost
    return best


def check(problem):
    result = solve(problem)
    expected = brute(problem)
    if expected is None:
        assert result['status'] == 'INFEASIBLE', (problem, result)
        return
    assert (result['status'], result['cost']) == ('OPTIMAL', expected), (problem, result, expected)
    assert sorted(result['order']) == sorted(problem['nodes'])
    assert set(result['selected']) == set(problem['groups'])
    variants = [next(v for v in opts if v['id'] == result['selected'][g])
                for g, opts in problem['groups'].items()]
    assert sum(v['cost'] for v in variants) == expected
    assert valid(variants, result['order'], problem.get('before', []))
    assert solve(problem) == result


cycle = dict(nodes=['a', 'b', 'c'], before=[['a', 'b']], groups={
    'left': [dict(id='fast', cost=0, before=[['b', 'c']]), dict(id='slow', cost=2)],
    'right': [dict(id='reverse', cost=0, before=[['c', 'a']]), dict(id='safe', cost=5)]})
check(cycle)
assert solve(cycle)['selected'] == {'left':'slow', 'right':'reverse'}
for budget in (0, 1, 4):
    result = solve(cycle, budget)
    assert result['status'] == 'UNKNOWN' and result['cost'] is None
    assert not result['selected'] and not result['order']
check(dict(nodes=[], groups={}))
check(dict(nodes=['n'], before=[['n','n']], groups={}))
check(dict(nodes=[], groups={'empty':[]}))
check(dict(nodes=[], groups={'x':[dict(id='t', cost=0, excludes=['t'])]}))
check(dict(nodes=[], groups={'x':[dict(id='t', cost=0, requires=['b'])],
                             'y':[dict(id='a', cost=0),dict(id='b', cost=1)]}))

# Independent groups need only a linear number of visits.
independent = dict(nodes=[], groups={
    str(i): [dict(id='a'+str(i),cost=0),dict(id='b'+str(i),cost=1)] for i in range(500)})
assert solve(independent, 1000)['cost'] == 0
for invalid in [None, dict(cycle, nodes=['a','a']), dict(cycle, before=[['b','z']]),
                dict(cycle, before=[['b']]), dict(cycle, groups={'g':[dict(id='a',cost=-1)]}),
                dict(cycle, groups={'g':[dict(id='a',cost=True)]}),
                dict(cycle, groups={'g':[dict(id='a',cost=1,requires=['missing'])]}),
                dict(cycle, groups={'g':[dict(id='a',cost=1),dict(id='a',cost=2)]})]:
    assert solve(invalid)['status'] == 'UNKNOWN', invalid

rng = random.Random(427)
for trial in range(400):
    nodes = list('abcd')[:rng.randint(1,4)]
    def edges():
        return [rng.choices(nodes,k=2) for _ in range(rng.choice([0,0,1,1,2]))]
    groups = {f'g{i}':[dict(id=f'v{i}_{j}', cost=rng.randrange(9), before=edges())
                        for j in range(rng.randint(1,3))]
              for i in range(rng.randint(1,5))}
    ids = [v['id'] for opts in groups.values() for v in opts]
    for opts in groups.values():
        for v in opts:
            for rule in ['requires','excludes']:
                if rng.randrange(3)==0:
                    v[rule] = rng.choices(ids,k=rng.randint(1,2))
    check(dict(nodes=nodes, before=edges(), groups=groups))
print('architecture solver: 400 exhaustive comparisons, 500 independent groups and budget checks passed')
