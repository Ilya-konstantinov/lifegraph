"""Joint replay of member release permutations over multiple users."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = """
#include <memory>
struct Reader {
    int value;
    int *p = nullptr;
    ~Reader() { if (p) *p = 1; }
};
struct Pair {
    std::shared_ptr<Reader> first;
    std::shared_ptr<Reader> second;
};
void change() {
    Pair p;
    p.first = std::make_shared<Reader>();
    p.second = std::make_shared<Reader>();
    p.first->p = &p.second->value;
}
void unchanged() {
    Pair p;
    p.first = std::make_shared<Reader>();
    p.second = std::make_shared<Reader>();
}
struct Other {
    std::shared_ptr<Reader> first;
    std::shared_ptr<Reader> second;
    ~Other() {}
};
void heap() {
    auto p = std::make_shared<Other>();
    p->first = std::make_shared<Reader>();
    p->second = std::make_shared<Reader>();
    p->first->p = &p->second->value;
}
"""
OPPOSITE = """
void opposite() {
    Pair p;
    p.first = std::make_shared<Reader>();
    p.second = std::make_shared<Reader>();
    p.second->p = &p.first->value;
}
"""
EXPLICIT = """
void explicit_order() {
    Pair p;
    p.first = std::make_shared<Reader>();
    p.second = std::make_shared<Reader>();
    p.first->p = &p.second->value;
    p.second.reset();
    p.first.reset();
}
"""
TRIPLE = """
struct Triple {
  std::shared_ptr<Reader> first, second, third;
};
void chain() {
    Triple p;
    p.first = std::make_shared<Reader>();
    p.second = std::make_shared<Reader>();
    p.third = std::make_shared<Reader>();
    p.first->p=&p.second->value;
    p.second->p=&p.third->value;
}
"""


def run(code, *args):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "sequence.cpp"
        path.write_text(code)
        out = path.with_suffix(".json")
        res = subprocess.run(
            [ROOT / "lifegraph", "--core", path, *args, "--json", out],
            check=True,
            capture_output=True,
            text=True,
        )
        report = json.loads(out.read_text())
        rows = {r["name"]: r for r in report["functions"]}
        return report["release_plan"], rows, res.stdout


plan, rows, text = run(PROGRAM)
assert rows["change"]["status"] == rows["heap"]["status"] == "INVALID", rows
assert rows["unchanged"]["status"] == "LIVE"
assert plan["status"] == "REVIEW" and len(plan["orders"]) == 2, plan
assert "Pair::first -> Pair::second" in text
assert {r["entry"] for r in plan["checks"]} == {
    rows[n]["id"] for n in ("change", "heap", "unchanged")
}
assert all(r["after"] == "LIVE" for r in plan["checks"])
assert sum(r["was_failing"] for r in plan["checks"]) == 2
assert all(c["swaps"] == 1 for c in plan["components"])

# A reversal would invalidate opposite(). Do not publish it even when the
# other component is independently repairable.
plan, rows, text = run(PROGRAM + OPPOSITE)
assert rows["opposite"]["status"] == "LIVE"
assert len(plan["orders"]) == 1, plan
assert any(r["entry"] == rows["opposite"]["id"] for r in plan["rejected"]), plan
assert "Pair::first -> Pair::second" not in text
assert {r["entry"] for r in plan["checks"]} == {rows["heap"]["id"]}

plan, rows, _ = run(PROGRAM + EXPLICIT, "--root", "explicit_order")
assert rows["explicit_order"]["status"] == "INVALID"
assert plan["status"] == "NONE" and not plan["orders"], plan

plan, rows, _ = run(PROGRAM + TRIPLE, "--root", "chain")
assert rows["chain"]["status"] == "INVALID"
assert plan["status"] == "REVIEW" and plan["components"][0]["swaps"] == 3, plan
assert plan["orders"][0]["old"][::-1] == plan["orders"][0]["release"], plan
assert plan["components"][0]["trials"] == 5
print("Release order replay preserves prior users and explicit resets")
