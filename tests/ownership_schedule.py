"""Regression cases for explicit, one-shot shutdown schedules."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.ownership.schedule import analyze

sample = ROOT / "benchmarks/iterator_schedule.json"
model = json.loads(sample.read_text())
r = analyze(model)
assert r["status"] == "repaired"
assert r["baseline"]["status"] == "deadlock"
assert r["baseline"]["trace"] == ["hold_iterator", "call_compact_sync", "detach"]
blocked = r["baseline"]["blocked"]
cycle = ["delete", "release_iterator", "return_from_compact", "complete_compaction", "delete"]
for source, target in zip(cycle, cycle[1:]):
    assert blocked[source]["waiting_for"] == [target]
assert r["plan"]["order"] == ["detach", "complete_compaction", "delete"]
assert r["plan"]["trace"] == [
    "hold_iterator", "call_compact_sync", "detach", "complete_compaction",
    "return_from_compact", "release_iterator", "delete",
]
assert analyze(dict(model, order=r["plan"]["order"]))["status"] == "ok"

# Returning from compact before deletion must be legal, otherwise no solution.
fixed = json.loads(sample.read_text())
fixed["events"]["complete_compaction"]["after"].append("delete")
r2 = analyze(fixed)
assert r2["status"] == "impossible" and r2["checked_orders"] == 6

# A successful path alone is insufficient. Neither unsafe release nor a
# possible deadlock on another path may pass the universal check.
race = {"events": {"release": {}, "delete": {"requires": ["release"]}}, "order": []}
assert analyze(race)["baseline"]["trace"] == ["delete"]
assert analyze(race)["baseline"]["status"] == "unsafe"
assert analyze(race)["status"] == "impossible"
assert analyze(dict(race, order=["delete", "release"]))["plan"]["order"] == ["release", "delete"]
race["events"]["release"] = {"unless": ["delete"]}
race["events"]["delete"] = {}
assert analyze(race)["baseline"]["status"] == "deadlock"
assert analyze(race)["baseline"]["trace"] == ["delete"]
race["events"]["release"] = {}
assert analyze(race)["plan"]["states"] == 4

for limit in (dict(max_states=1), dict(max_states=4), dict(max_orders=1)):
    result = analyze(model, **limit)
    assert result["status"] == "unknown" and result["plan"] is None
assert analyze(model, max_states=12, max_orders=2) == r

for invalid in [{}, dict(model, extra=True), dict(model, order=["delete"] * 2),
                dict(model, order=["unknown"]), dict(model, order="delete"),
                {"events": {"e": {"after": ["typo"]}}, "order": []},
                {"events": {"e": {"aftr": []}}, "order": []}]:
    try:
        analyze(invalid)
    except ValueError:
        pass
    else:
        raise AssertionError(invalid)


def run(file):
    return subprocess.run([sys.executable, ROOT / "python/ownership_schedule.py", file],
                          capture_output=True, text=True, timeout=10)


cli = run(sample)
assert cli.returncode == 0 and json.loads(cli.stdout) == r
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "protocol.json"
    path.write_text(json.dumps(fixed))
    assert run(path).returncode == 1
    path.write_text('{"events":{"e":{}, "e":{}}, "order":[]}')
    assert run(path).returncode == 2

print("ownership schedule regressions passed")
