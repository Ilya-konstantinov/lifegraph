"""Half-open time, byte ranges, alignment, region identity and Lean replay."""
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'python'))
from lifegraph.formal.placement import verify
from lifegraph.formal.verify import replay


def expect(rows, status, dest=None):
    result = verify(rows, dest)
    assert result['status'] == status, (rows, result)
    if status == 'UNKNOWN':
        assert result.get('reason')


a = dict(id='a', start=0, end=4, uses=[0, 3], size=8, align=4, offset=0,
         region='memory', capacity=16, base_align=8, owner_start=-1, owner_end=8)
b = dict(a, id='b', start=4, end=8, uses=[4, 7])
c = dict(a, id='c', offset=8, start=-1, end=8, uses=[-1])
d = dict(a, id='d\n#error "x"', region='external-α', capacity=8, base_align=4)
with tempfile.TemporaryDirectory() as work:
    dest = Path(work)/'Placement.lean'
    expect([a, b, c, d], 'PROVED', dest)
    code = dest.read_text()
    assert 'theorem placement_feasible' in code and 'native_decide' not in code
    replay(code)
    expect([a], 'UNKNOWN', dest)
    assert dest.read_text() == code
    other = Path(work)/'reject.lean'
    expect([a, dict(b, start=3)], 'UNKNOWN', other)
    assert not other.exists()

expect([d, c, b, a], 'PROVED')
expect([], 'PROVED')
for fields in [
    dict(start=4, uses=[]), dict(start=-2), dict(end=9), dict(uses=[-1]),
    dict(uses=[4]), dict(size=0), dict(size=17), dict(align=0), dict(base_align=0),
    dict(offset=1), dict(base_align=6), dict(offset=-1), dict(align=True),
    dict(id=' '), dict(region=''), dict(uses=[2.5])
]:
    expect([dict(a,**fields)], 'UNKNOWN')
for fields in [dict(owner_start=-2), dict(owner_end=9), dict(capacity=32), dict(base_align=16)]:
    expect([a, dict(b, **fields)], 'UNKNOWN')
expect([a, dict(c,offset=4)], 'UNKNOWN')
expect([a, dict(d,id='a')], 'UNKNOWN')
for malformed in [None, [{}], '[]', [dict(uses=[])]]:
    expect(malformed, 'UNKNOWN')
with patch('lifegraph.formal.placement.replay',side_effect=ValueError('Lean unavailable')):
    expect([a], 'UNKNOWN')
print('placement Lean: uses, bounds, alignment, region identity, address reuse and mutations passed')
