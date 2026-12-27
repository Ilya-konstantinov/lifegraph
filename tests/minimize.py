"""Cross-check exact search with independent exhaustive prefix replay."""
from itertools import combinations
from pathlib import Path
import random
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.ownership import minimize as opt


def brute(paths, candidates, weights):
    best = None
    names = sorted(candidates)
    for k in range(len(names) + 1):
        for chosen in combinations(names, k):
            cost = ops = 0
            valid = True
            for path in paths:
                original = changed = 0
                for op, token in path:
                    if op == 'use':
                        continue
                    delta = 1 if op == 'acquire' else -1
                    original += delta
                    if token in chosen:
                        cost += weights.get(token, 1)
                        ops += 1
                    else:
                        changed += delta
                    if bool(original) != bool(changed):
                        valid = False
                        break
                if not valid:
                    break
            if valid:
                mask = sum(1 << i for i, t in enumerate(names) if t in chosen)
                best = max(best or (0, 0, 0, 0, ()), (cost, ops, k, mask, chosen))
    return best[0], best[1], list(best[4])


def edge(*tokens):
    return [('acquire', 'root'), *(('acquire', t) for t in tokens), ('release', 'root')]


# A single retained token can cover multiple paths. The most useful token
# changes when the cost of each reference-count update changes.
paths = [edge('a', 'b'), edge('b', 'c')]
with tempfile.TemporaryDirectory() as work:
    cert = Path(work)/'Opt.lean'
    result = opt.optimize(paths, ['a', 'b', 'c'], {'a': 4, 'c': 3}, cert)
    assert result['status'] == 'PROVED' and result['removed'] == ['a', 'c'], result
    assert (result['cost_saved'], result['operations_saved']) == (7, 2)
    assert 'theorem verified1' in cert.read_text()
    assert opt.optimize(paths, ['a'], certificate=cert)['status'] == 'UNKNOWN'
    result = opt.optimize(paths, ['a', 'b', 'c'], {'b': 3})
    assert result['status'] == 'PROVED' and result['removed'] == ['b'], result
    assert result['cost_saved'] == 6 and result['operations_saved'] == 2

repeat = [('acquire', 'root')] + [('acquire', 'a'), ('use', 'a'), ('release', 'a')] * 2
result = opt.optimize([repeat, repeat], {'root', 'a'})
assert result['status'] == 'PROVED' and result['removed'] == ['a'], result
assert result['cost_saved'] == 8 and result['operations_saved'] == 8
assert opt.optimize([edge('a')], {'a'})['removed'] == []

for bad in [([], []), (paths, ['missing']), (paths, ['a', 'a']), (paths, ['a'], {'c': 1}),
            (paths, ['a'], {'a': -1}), (paths, ['a'], {'a': True}), (paths, ['a'], {'a': 1.5}),
            ([[('use', 'a')]], {'a'}), ([repeat * 40], {'a'})]:
    assert opt.optimize(*bad)['status'] == 'UNKNOWN', bad

with patch.object(opt, 'MAX_STATES', 1), patch.object(opt.holds, 'check') as checker:
    result = opt.optimize(paths, ['a', 'b', 'c'])
    assert result['status'] == 'UNKNOWN' and not result['removed'], result
    checker.assert_not_called()
with patch.object(opt.holds, 'check', return_value={'status': 'UNKNOWN', 'reason': 'no Lean'}):
    result = opt.optimize(paths, {'a'})
    assert result['status'] == 'UNKNOWN' and not result['removed'] and result['reason'] == 'no Lean'

# Compare the search itself without paying for a Lean process per random case.
rng = random.Random(4201)
for _ in range(250):
    pool = list('abcdefg')[:rng.randint(1, 7)]
    sample = []
    for _ in range(rng.randint(1, 6)):
        tokens = rng.sample(pool, rng.randint(1, len(pool)))
        p = edge(*tokens)
        rng.shuffle(tokens)
        for t in tokens[:rng.randint(0, len(tokens))]:
            p.extend([('use', t), ('release', t)])
        sample.append(p)
    candidates = sorted({t for p in sample for _, t in p if rng.random() < 0.8})
    weights = {t: rng.randrange(6) for t in candidates if rng.random() < 0.7}
    actual = opt._solve(sample, candidates, weights)
    assert (actual['cost_saved'], actual['operations_saved'], actual['removed']) == brute(
        sample, candidates, weights), (sample, candidates, weights, actual)

print('minimize: 250 exhaustive comparisons, weighted choices, limits and Lean certificates passed')
