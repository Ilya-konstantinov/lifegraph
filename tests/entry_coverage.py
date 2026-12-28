"""Report where the first unknown effect arose, including linked callees."""

import json
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = """#include <memory>
struct Item { int x; };
Item value() { return {}; }
void effect() { static int pending; ++pending; }
void nested() { effect(); }
void client() { nested(); }
void opaque();
void external() { opaque(); }
void input(std::weak_ptr<Item> p) {}
void release(int *p) { delete p; }
void recursion() { recursion(); }
void good() {}
"""

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "entries.cpp"
    source.write_text(PROGRAM)
    out = source.with_suffix(".json")
    run = subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", out],
        check=True,
        text=True,
        capture_output=True,
    )
    report = json.loads(out.read_text())
    rows = {r["name"]: r for r in report["functions"]}
    coverage = report["entry_coverage"]
    stages = {
        "value": "definition",
        "effect": "operation",
        "nested": "operation",
        "client": "operation",
        "external": "link",
        "input": "input",
        "release": "execution",
        "recursion": "budget",
    }
    assert coverage["statuses"] == {"LIVE": 1, "UNKNOWN": len(stages)}, coverage
    assert coverage["unknown_by_stage"] == Counter(stages.values()), coverage
    assert coverage["unknown_in_callees"] == 3, coverage
    assert "first_stop" not in rows["good"]
    for name, stage in stages.items():
        row = rows[name]
        assert row["status"] == "UNKNOWN", row
        stop = row["first_stop"]
        assert stop["stage"] == stage and stop["detail"] in row["reason"], row
        assert stop["location"].startswith(str(source) + ":"), stop
        assert stop["frames"][0] == row["id"], stop
    assert rows["client"]["first_stop"]["frames"] == [
        rows[n]["id"] for n in ("client", "nested", "effect")
    ]
    assert rows["client"]["first_stop"]["location"] == rows["effect"]["first_stop"]["location"]
    assert "call chain client -> nested -> effect" in run.stdout
    assert len(rows["recursion"]["first_stop"]["frames"]) == 16

print("Entry coverage counts, stage, source location and call chain OK")
