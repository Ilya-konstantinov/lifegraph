"""Check the edges selected by short-circuit expressions and scalar switches."""

import json
import subprocess
import tempfile
from itertools import product
from operator import and_, or_
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
struct Node {
  int value;
  std::shared_ptr<Node> next;
};
void skip() {
  int* p = nullptr;
  if (p && *p) *p = 1;
  if (!p || *p) return;
  *p = 2;
}
void linked() {
  auto p = std::make_shared<Node>();
  if (p && p->next && p->next->value) p->next->value = 1;
  if ((p == nullptr || p->next != nullptr) && p->next->value) p.reset();
  if (!p || !p->next) return;
  p->next->value++;
}
void negated() {
  auto p = std::make_shared<int>();
  int *q = nullptr;
  if (!(p && q)) return;
  *q = 1;
}
void nested() {
  auto p = std::make_shared<int>();
  int *q = nullptr;
  if (!(!q && !(q || !p))) *q = 1;
  if (!(q || p) || !!(q && p)) *q = 2;
  if (p && !(q || !p)) return;
  *q = 3;
}
void invalid() {
  int *p = nullptr;
  if (p || *p) return;
}
void invalid_negated() {
  int *p = nullptr;
  if (!(p && *p)) *p = 1;
}
int *consume(int *p) { delete p; return nullptr; }
void once() {
  auto p = new int(0);
  if (!(consume(p) && *p)) return;
  *p = 2;
}
void once_right() {
  auto p = new int(0);
  if (p && consume(p)) *p = 2;
}
void skip_call() {
  int *p = nullptr;
  auto q = new int(0);
  if (p && consume(q)) return;
  delete q;
}
int take(int *p) { delete p; return 0; }
void switch_once() {
  auto p = new int(0);
  switch (take(p)) {
    case 0: break;
    case 1: break;
    default: break;
  }
}
void owner_temporary() {
  auto p = std::make_shared<Node>();
  std::weak_ptr<Node> w = p;
  if (w.lock() && p->value) p.reset();
}
void choices(int mode) {
  int *p = nullptr;
  switch (mode) {
    case 1: break;
    case 2: *p = 1; break;
    default: break;
  }
}
void unsupported(int *p, bool flag) {
  if (p && (flag ? p : nullptr)) *p = 1;
}
"""

# Each generated function traps on its true branch. Evaluate the expected
# truth table independently, covering both groupings and both negations.
expected = {}
cases = []
ops = {"&&": and_, "||": or_}
bits = (False, True)
for left, right, inner, outer, group_left in product(ops, ops, bits, bits, bits):
    negate = "!" if inner else ""
    if group_left:
        expr = f"{negate}(a {left} b) {right} c"
    else:
        expr = f"a {left} {negate}(b {right} c)"
    if outer:
        expr = f"!({expr})"
    for a, b, c in product(bits, repeat=3):
        if group_left:
            truth = ops[right](ops[left](a, b) ^ inner, c)
        else:
            truth = ops[left](a, ops[right](b, c) ^ inner)
        name = f"guard_{len(expected)}"
        expected[name] = ("INVALID" if truth ^ outer else "LIVE", expr, a, b, c)
        bindings = "".join(
            f"int *{var} = {'own.get()' if value else 'nullptr'};"
            for var, value in zip("abc", (a, b, c))
        )
        cases.append(
            f"void {name}() {{ auto own = std::make_unique<int>(); {bindings}"
            f"int *bad = nullptr; if ({expr}) *bad = 1; }}"
        )

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "short.cpp"
    output = Path(tmp) / "short.json"
    source.write_text(SOURCE + "\n".join(cases))
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", output],
        check=True,
        capture_output=True,
    )
    report = json.loads(output.read_text())
    rows = {row["name"]: row for row in report["functions"]}
    for name, case in expected.items():
        assert rows[name]["status"] == case[0], (case, rows[name])
    for name in ("skip", "linked", "negated", "nested", "once", "once_right", "skip_call"):
        assert rows[name]["status"] == "LIVE", rows[name]
    for name in ("invalid", "invalid_negated"):
        assert rows[name]["status"] == "INVALID", rows[name]
    for name in ("once", "once_right", "skip_call", "switch_once"):
        assert rows[name]["status"] == "LIVE", rows[name]
        assert [x["action"] for x in rows[name]["observations"]] == ["delete"], rows[name]
    assert rows["choices"]["status"] == "MAYBE", rows["choices"]
    for name in ("unsupported", "owner_temporary"):
        assert rows[name]["status"] == "UNKNOWN", rows[name]

print("Short-circuit guards, skipped and single effects, nested negation and switches OK")
