"""Loop convergence and generation identity through the public Clang frontend."""

import json
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# Compile only. Some paths intentionally use expired aliases or omit a release.
FIXTURE = r"""
#include <memory>

void balanced(unsigned count) {
  while (count) {
    --count;
    auto first = new int(0);
    auto second = new int(0);
    *first = 1;
    delete first;
    *second = 2;
    delete second;
  }
}

void automatic(unsigned count) {
  while (count) {
    --count;
    auto owner = std::make_shared<int>(0);
    auto view = owner;
    *view = 1;
  }
}

void outstanding(unsigned count) {
  int *last = nullptr;
  while (count) {
    --count;
    last = new int(0);
  }
  delete last; // balanced for zero and one iteration only
}

void expired_manual(unsigned count) {
  int *prior = nullptr;
  while (count) {
    --count;
    auto fresh = new int(0);
    if (prior) *prior = 1;
    prior = fresh;
    delete fresh;
  }
}

void expired_automatic(unsigned count) {
  int *prior = nullptr;
  while (count) {
    --count;
    auto fresh = std::make_shared<int>(0);
    if (prior) *prior = 1;
    prior = fresh.get();
  }
}

void alternatives(unsigned count, bool side) {
  while (count) {
    --count;
    auto owner = std::make_shared<int>(0);
    auto left = owner;
    auto right = owner;
    auto alias = owner.get();
    owner.reset();
    if (side) left.reset(); else right.reset();
    *alias = 1;
  }
}

void opaque(int *);
void unknown(unsigned count) {
  while (count) {
    --count;
    auto owner = std::make_shared<int>(0);
    auto copy = owner;
    opaque(copy.get());
  }
}
"""

with tempfile.TemporaryDirectory() as work:
    source = Path(work) / "loops.cpp"
    source.write_text(FIXTURE)
    subprocess.run(
        [
            os.environ.get("CXX", "clang++"),
            "-std=c++20",
            "-c",
            source,
            "-o",
            source.with_suffix(".o"),
        ],
        check=True,
    )
    output = Path(work) / "loops.json"
    proc = subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", output],
        text=True,
        capture_output=True,
        timeout=60,
    )
    assert proc.returncode == 0, (proc.stdout, proc.stderr)
    report = json.loads(output.read_text())

rows = {row["name"]: row for row in report["functions"]}
for name in ("balanced", "automatic", "alternatives"):
    row = rows[name]
    assert row["status"] == "LIVE" and row["merged"] > 0, (name, row["status"], row["reason"])
    assert "placement" not in row, (name, row["placement"])
    events = row["observations"]
    assert any(o["action"] == "access" for o in events) and all(o["live"] for o in events)

leak = rows["outstanding"]
assert leak["status"] in {"UNKNOWN", "MAYBE", "INVALID"}, leak["status"]
assert "placement" not in leak
for name in ("expired_manual", "expired_automatic"):
    row = rows[name]
    assert row["status"] in {"MAYBE", "INVALID"}, (name, row["status"], row["reason"])
    assert any(
        o["action"] == "access" and not o["live"] and o["object"] for o in row["observations"]
    ), name
assert rows["unknown"]["status"] == "UNKNOWN", rows["unknown"]["status"]

plan = report["plan"]
assert plan["status"] == "CHECKED" and plan["replayed"], plan
labels = {site: label.split(" at ")[0] for site, label in plan["labels"].items()}
assert {labels[s] for s in plan["kept"]} == {"alternatives::left", "alternatives::right"}, plan
assert {labels[s] for s in plan["borrowed"]} == {"automatic::view"}, plan
assert all([site] in plan["requirements"] for site in plan["kept"]), plan
print(
    "Domain: balanced loops, outstanding allocations, generation identity, owner choices and unknown effects OK"
)
