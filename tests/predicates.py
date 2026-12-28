"""Preserve repeated immutable Boolean choices without assuming scalar stability."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <memory>
void repeated(bool stop) {
  auto p = std::make_shared<int>();
  if (stop) p.reset();
  if (!stop) *p = 1;
}
void early(bool stop) {
  int* p = nullptr;
  if (stop) return;
  if (!!stop) *p = 1;
}
void changed(bool stop) {
  auto p = std::make_shared<int>();
  if (stop) p.reset();
  stop = !stop;
  if (!stop) *p = 1;
}
void independent(bool first, bool second) {
  auto p = std::make_shared<int>();
  if (first) p.reset();
  if (!second) *p = 1;
}
void test(int *p, bool use) { if (use) *p = 1; }
void propagate(bool use) {
  auto p = std::make_shared<int>();
  if (!use) p.reset();
  test(p.get(), use);
}
void safe() { test(nullptr, false); }
void bad() { test(nullptr, true); }
void release(int *p, bool done) { if (done) delete p; }
void returning(bool done) {
  int *p = new int(0);
  release(p, done);
  if (!done) delete p;
}
void nested(bool done) {
  int *p = new int(0);
  if (!done) {
    release(p, done);
    delete p;
  } else {
    release(p, done);
  }
}
void looping(bool repeat) {
  int* p = nullptr;
  while (repeat) {}
  if (repeat) *p = 1;
}
void reused(bool a, bool b) {
  auto p = new int(0);
  release(p, a);
  release(p, b);
}
void same(bool a) { independent(a, a); }
void escaped(bool b) {
  int* p = nullptr;
  if (b) return;
  bool& alias = b;
  alias = true;
  if (b) *p = 1;
}
"""
with tempfile.TemporaryDirectory() as work:
    src = Path(work) / "choices.cpp"
    out = src.with_suffix(".json")
    src.write_text(PROGRAM)
    subprocess.run(
        [ROOT / "lifegraph", "--core", src, "--json", out], check=True, capture_output=True
    )
    data = json.loads(out.read_text())
    rows = {r["name"]: r for r in data["functions"]}
    for name in (
        "repeated",
        "early",
        "propagate",
        "safe",
        "returning",
        "nested",
        "looping",
        "same",
    ):
        row = rows[name]
        assert row["status"] == "LIVE" and row["refined_branches"] > 0, row
    assert rows["bad"]["status"] == "INVALID"
    assert rows["independent"]["status"] == "MAYBE"
    for name in ("changed", "escaped", "reused"):
        assert rows[name]["status"] in ("MAYBE", "INVALID", "UNKNOWN"), rows[name]
print("Immutable Boolean paths, call-site constants, changes and aliasing OK")
