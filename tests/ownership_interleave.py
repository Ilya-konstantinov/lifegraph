"""Finite models checked by Lean including counterfactual writer policies."""
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.ownership.interleave import analyze

models = json.loads((ROOT / 'benchmarks/ownership_interleave.json').read_text(encoding='utf-8'))


def expect(model, status, count=None):
    row = analyze(model)
    assert row['status'] == status, row
    if count is not None:
        assert row['schedules'] == count, row
    return row.get('witness', {})


sizes = models['GetApproximateSizes']
compact = models['CompactMemTable']
expect(sizes, 'PROVED', 2)
expect(compact, 'PROVED', 3)
w = expect(models['Get'], 'REFUTED', 6)
assert w['event'] == 'writer: replace current'
assert w['event_index'] < w['schedule'].index('reader: use snapshot')

changed = dict(compact, assumptions=['There is a second writer.'],
               threads=dict(compact['threads'], other=['lock db', 'replace current', 'unlock db']))
assert expect(changed, 'REFUTED', 12)['event'] == 'other: replace current'
changed = dict(sizes, assumptions=['Writer uses a different lock.'],
               threads=dict(sizes['threads'], writer=['lock aux', 'replace current', 'unlock aux']))
expect(changed, 'REFUTED', 56)

# Transferring mem to imm preserves its strong hold. Flushing imm can
# invalidate a borrow even when mem is immediately populated anew.
m = dict(models['Get'], assumptions=['Transfer before optional flush.'], initial=['mem'],
         threads=dict(reader=['lock db', 'acquire mem snapshot', 'unlock db', 'use snapshot',
                              'lock db', 'release snapshot', 'unlock db'],
                      writer=['lock db', 'transfer mem imm', 'replace mem', 'unlock db']))
expect(m, 'PROVED')
m['threads']['writer'].insert(-1, 'drop imm')
assert expect(m, 'REFUTED')['event'] == 'writer: drop imm'

expect(dict(sizes, complete=False), 'UNKNOWN')
expect(dict(sizes, remove=['absent']), 'UNKNOWN')
expect(dict(sizes, threads=dict(sizes['threads'], unknown=['opaque'])), 'UNKNOWN')
expect(dict(sizes, threads=dict(sizes['threads'], writer=['drop current'])), 'UNKNOWN')
expect(dict(sizes, threads=dict(sizes['threads'],
            a=['lock x','lock y','unlock y','unlock x'],
            b=['lock y','lock x','unlock x','unlock y'])), 'UNKNOWN')
print('ownership interleavings: Lean replay, extra writer, locks, transfer, release, incomplete models passed')
