"""Check explicit lifetime alternatives and a shared fixed-price region."""
from copy import deepcopy
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.architecture.policy import generate
from lifegraph.architecture.solver import solve

example = json.loads((ROOT / 'examples/architecture-policy.json').read_text())
problem = generate(example)
assert problem['baseline_cost'] == 12
assert all(x.startswith('policy:') for x in problem['nodes'] + list(problem['groups']))
solution = solve(problem)
assert solution['status'] == 'OPTIMAL' and solution['cost'] == 9, solution
assert set(solution['selected'].values()) == {
    'policy:open:frame', 'policy:region:mesh:frame', 'policy:region:pixels:frame'}
order = [n.split(':')[-1] for n in solution['order']]
assert max(order.index('decoder'), order.index('renderer')) < order.index('session') < order.index('application')

for key in example['resources']:
    single = deepcopy(example)
    del single['resources'][key]
    r = solve(generate(single))
    assert r['cost'] == 5 and r['selected']['policy:gate:frame'] == 'policy:closed:frame', r

blocked = deepcopy(example)
blocked['before'].append(['session', 'renderer'])
r = solve(generate(blocked))
assert r['status'] == 'OPTIMAL' and r['cost'] == 11, r
assert r['selected']['policy:resource:mesh'] == 'policy:retain:mesh'
assert r['selected']['policy:resource:pixels'] == 'policy:transfer:pixels:application'

cyclic = deepcopy(example)
cyclic['before'].append(['application', 'session'])
assert solve(generate(cyclic))['status'] == 'INFEASIBLE'

# Individually cheapest transfers conflict because each requires the other's owner to outlive it.
paired = dict(version=1, objects=['x', 'y'], before=[], regions={}, resources={
    'a': dict(clients=['x'], owners={'y': 0}, regions={}, retain_cost=8),
    'b': dict(clients=['y'], owners={'x': 0}, regions={}, retain_cost=2)})
assert solve(generate(paired))['cost'] == 2

for path, value in [
    (['version'], True), (['objects'], ['dup', 'dup']), (['before'], [['session','ghost']]),
    (['before'], [['session','session']]), (['resources'], {}), (['resources','mesh','clients'], []),
    (['resources','mesh','retain_cost'], -1), (['resources','mesh','regions'], {'absent': 1}),
    (['resources','mesh','owners'], {'renderer': 2}), (['regions','frame','open_cost'], True),
    (['regions','frame','owner'], 'ghost'), (['regions','frame','extra'], True),
    (['resources','mesh','clients'], [{}]), (['resources','mesh','owners'], {'x:y': 0})]:
    bad = deepcopy(example)
    obj = bad
    for part in path[:-1]:
        obj = obj[part]
    obj[path[-1]] = value
    try:
        generate(bad)
    except ValueError:
        pass
    else:
        raise AssertionError((path, value))
print('Policy: shared opening cost, conflicting transfers, cycle and invalid inputs passed')
