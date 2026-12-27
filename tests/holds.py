"""Integration tests for finite simultaneous hold demotion. Requires Lean."""
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.formal.holds import check
from lifegraph.formal.verify import replay


def expect(paths, remove, status, output=None):
    answer = check(paths, remove, output)
    assert answer['status'] == status, answer
    if status == 'UNKNOWN':
        assert answer['reason'], answer
    return answer


root = ('acquire', 'root')
a = ('acquire', 'a')
b = ('acquire', 'b')
drop_root = ('release', 'root')
drop_a = ('release', 'a')
use_a = ('use', 'a')
safe = [root, a, use_a, drop_a, a, drop_a, drop_root]
# Redundant separately, necessary together. The final state is still live.
shared = [root, a, b, drop_root, use_a]
expect([safe, shared], {'a'}, 'PROVED')
expect([shared], {'b'}, 'PROVED')
expect([safe], set(), 'PROVED')
assert expect([[root]], {'root'}, 'REFUTED')['witness'] == {'path': 0, 'step': 0}

with tempfile.TemporaryDirectory() as work:
    out = Path(work)/'HoldsProof.lean'
    result = expect([safe, shared], {'b', 'a'}, 'REFUTED', out)
    assert result['witness'] == {'path': 1, 'step': 3}, result
    text = out.read_text()
    assert 'theorem verified0' in text and 'theorem witness1' in text
    forged = text.replace('path1.take 4', 'path1.take 3')
    assert text != forged
    try:
        replay(forged)
    except ValueError as exc:
        assert 'Lean' in str(exc)
    else:
        raise AssertionError('forged witness accepted')
    expect([safe], {'a'}, 'UNKNOWN', out)
    assert out.read_text() == text
    label = 'example-α\n#error "invalid"'
    expect([[root, ('acquire', label), ('use', label)]], {label}, 'PROVED')

for paths, remove in [
        ([], set()), ([safe], 'a'), ([safe], {'typo'}), ([safe], {None}),
        ([None], set()), ([[root, root]], set()), ([[drop_root]], set()),
        ([[root, drop_root, a]], {'a'}), ([[root, a, drop_a, use_a]], {'a'}),
        ([[root, a, drop_a, drop_a]], {'a'}), ([[('create', 'root')]], set()),
        ([[('acquire',)]], set()), ([[('acquire', '')]], set()),
        ([[root, a, drop_root, drop_root]], {'a'}), ([shared, [use_a]], {'a', 'b'})]:
    expect(paths, remove, 'UNKNOWN')

with patch('lifegraph.formal.holds.replay', side_effect=ValueError('Lean unavailable')):
    expect([safe], {'a'}, 'UNKNOWN')
    expect([shared], {'a', 'b'}, 'UNKNOWN')

print('holds: simultaneous removal, checked prefix witnesses, malformed traces and Lean failure')
