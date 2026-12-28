"""Extract concurrent callback contracts from real C++ via the typed core."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXAMPLE = ROOT / "examples/shutdown.cpp"


def analyze(source):
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp) / "report.json"
        subprocess.run(
            [ROOT / "lifegraph", "--core", source, "--json", report],
            check=True,
            capture_output=True,
            timeout=30,
        )
        result = json.loads(report.read_text())
        rows = result["shutdown"]
        assert all(row["function"] and row["location"] for row in rows)
        return {row["name"]: row for row in rows}


rows = analyze(EXAMPLE)
assert set(rows) == {"early_drop", "drained"}, rows
assert rows["drained"]["status"] == "safe"
race = rows["early_drop"]
assert race["status"] == "unsafe" and race["reason"] == "field_in_use", race
assert race["trace"][-1] == "destroy_field:cache"
assert race["trace"].index("begin") < race["trace"].index("unsubscribe")

with tempfile.TemporaryDirectory() as tmp:
    model = Path(tmp) / "protocol.json"
    baseline = {"events": race["events"], "before": race["before"]}
    assert race["repair"] and race["replay"] == "safe"
    for extra, code in (([], 1), (race["repair"], 0)):
        model.write_text(json.dumps(dict(baseline, before=baseline["before"] + extra)))
        replay = subprocess.run(
            [ROOT / "lifegraph", "--protocol", model], capture_output=True, text=True, timeout=10
        )
        assert replay.returncode == code, replay
    path = Path(tmp) / "contracts.cpp"
    path.write_text(r"""
[[clang::annotate("lifegraph.callback:x,y")]] void start();
[[clang::annotate("lifegraph.unsubscribe")]] void close();
[[clang::annotate("lifegraph.destroy_field:y")]] void second();
[[clang::annotate("lifegraph.destroy_field:z")]] void unrelated();
[[clang::annotate("lifegraph.release")]] void release_buffer();
[[clang::annotate("lifegraph.callback:x,x")]] void duplicate();
[[clang::annotate("lifegraph.drain")]] void wait_for(int);
[[clang::annotate("lifegraph.drani")]] void typo();
void unsubscribe();
void drain();
void field_overlap() { start(); close(); second(); }
void no_overlap() { start(); unrelated(); close(); }
void too_early() { start(); release_buffer(); }
void uncontracted() { start(); unsubscribe(); drain(); }
void missing_registration() { close(); second(); }
void branch(bool b) { start(); if (b) close(); second(); }
void unknown_call() { start(); close(); drain(); second(); }
void invalid() { duplicate(); close(); }
void wrong_order() { close(); start(); second(); }
void repeated() { start(); close(); close(); }
void with_arg() { start(); wait_for(1); }
void misspelled() { start(); typo(); }
void indirect(void (*p)()) { start(); p(); second(); }
""")
    rows = analyze(path)
    assert set(rows) == {"field_overlap", "no_overlap", "too_early"}, rows
    assert rows["field_overlap"]["reason"] == "field_in_use"
    assert rows["no_overlap"]["status"] == "safe"
    assert rows["too_early"]["reason"] == "release_before_destroy"

print("C++ shutdown contract extraction passed")
