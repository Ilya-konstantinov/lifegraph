"""Regression cases and independent byte-occupancy oracle for region plans."""
import json
from pathlib import Path
import random
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.ownership.regions import analyze, _verify

example = ROOT / 'examples' / 'regions.json'
data = analyze(json.loads(example.read_text()))
assert data['status'] == 'CHECKED'
assert data['clock'] == 't' and data['peak_live_bytes'] == 4256
assert data['retained_byte_ticks'] == 4096*3 + 3072 + 96
assert data['records']['callback']['retained_ticks'] is None
a = data['arena']
assert a['bytes'] == 4224 and a['alignment'] == 128
assert a['no_reuse_bytes'] == 7296 and a['reserved_plus_external_peak'] == 4288
assert a['offsets'] == {'scene': 0, 'decode': 128, 'upload': 128}
assert json.loads(subprocess.check_output(
    [sys.executable, ROOT/'python/ownership_regions.py', example, '--json'])) == data

for offsets, size, align in [
        (dict(a['offsets'], decode=0), 4224, 128),
        (dict(a['offsets'], upload=129), 4224, 128),
        (dict(a['offsets'], callback=5000), 5100, 128),
        (a['offsets'], 4223, 128), (a['offsets'], 4224, 64)]:
    try:
        _verify(data['records'], offsets, size, align)
    except ValueError:
        pass
    else:
        raise AssertionError('accepted invalid layout')

alloc = dict(op='alloc', id='a', size=5, align=8)
use, free, escape = [dict(op=op, id='a') for op in ('use', 'free', 'escape')]
for events in [[], [free], [use], [escape], [alloc], [alloc, escape],
               [alloc, alloc, free], [alloc, free, alloc, free],
               [alloc, free, free], [alloc, free, escape], [alloc, free, use],
               [dict(alloc, size=True), free], [dict(alloc, size=-1), free],
               [dict(alloc, align=0), free], [dict(alloc, align=3), free],
               [dict(alloc, t=1), dict(free, t=0)], [alloc, dict(free, t=2)],
               [alloc, dict(free, op='other')], [alloc, dict(free, size=1)]]:
    assert analyze({'events': events})['status'] == 'UNKNOWN', events

outside = analyze({'events': [alloc, escape, use, free]})
assert outside['arena']['bytes'] == outside['retained_byte_ticks'] == 0
assert outside['peak_live_bytes'] == 5
no_use = analyze({'events': [alloc, free]})
assert no_use['retained_byte_ticks'] == 5
assert no_use['records']['a']['last_use'] is None

rng = random.Random(42)
for _ in range(300):
    events, active = [], set()
    for i in range(35):
        key = str(i)
        if active and rng.random() < 0.6:
            key = rng.choice(sorted(active))
            op = rng.choice(['free', 'free', 'escape', 'use'])
            events.append(dict(id=key, op=op))
            if op == 'free':
                active.remove(key)
        else:
            active.add(key)
            events.append(dict(id=key, op='alloc', size=rng.randint(1, 25),
                               align=2**rng.randrange(6)))
    events.extend(dict(id=key, op='free') for key in sorted(active))
    result = analyze({'events': events})
    assert result['status'] == 'CHECKED'
    arena = result['arena']
    escaped = {e['id'] for e in events if e['op'] == 'escape'}
    live, occupied = {}, set()
    peak = peak_inside = 0
    for event in events:
        key = event['id']
        if event['op'] == 'alloc':
            size, align = event['size'], event['align']
            live[key] = size
            if key not in escaped:
                offset = arena['offsets'][key]
                assert offset % align == 0 and offset + size <= arena['bytes']
                # First-fit oracle tries each aligned address, one byte at a time.
                for candidate in range(0, offset, align):
                    assert occupied.intersection(range(candidate, candidate+size))
                assert occupied.isdisjoint(range(offset, offset+size))
                occupied.update(range(offset, offset+size))
        elif event['op'] == 'free':
            size = live.pop(key)
            if key not in escaped:
                offset = arena['offsets'][key]
                occupied.difference_update(range(offset, offset+size))
        peak = max(peak, sum(live.values()))
        peak_inside = max(peak_inside, len(occupied))
    assert peak == result['peak_live_bytes']
    assert peak_inside == arena['peak_live_bytes']
    assert peak_inside <= arena['bytes'] <= arena['no_reuse_bytes']
print('regions: invalid traces, escaping objects, placement verifier and 300 byte-oracle cases passed')
