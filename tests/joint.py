"""A union of successful ownership plans can fail on a concrete CFG path."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
struct Ring { int n; std::shared_ptr<Ring> next, back; };
void compatible(bool branch) {
  auto a=std::make_shared<Ring>();
  auto b=std::make_shared<Ring>();
  a->next=b;
  b->back=a;
  auto copy=a;
  if (branch) copy->n=1;
  else copy->n=2;
}
struct Child { std::shared_ptr<Child> held; };
void external() {
  auto target=std::make_shared<Child>();
  auto source=std::make_shared<Child>();
  source->held=target;
}
struct Double { std::shared_ptr<Double> one,two; };
void supported(){
  auto target=std::make_shared<Double>();
  auto source=std::make_shared<Double>();
  source->one=target;
  source->two=target;
  auto owner=source->two;
}
void opaque();
void unknown() { opaque(); }
void invalid() { auto p=new int(1); delete p; *p=2; }
"""
CONFLICT = r"""
#include <memory>
struct Ring { int n; std::shared_ptr<Ring> next, back; };
void clash() {
  auto a=std::make_shared<Ring>();
  auto b=std::make_shared<Ring>();
  a->next=b;
  b->back=a;
  auto copy=a;
  a.reset();
  copy->n=1;
}
"""


def analyze(text):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "joint.cpp"
        path.write_text(text)
        report = Path(tmp) / "report.json"
        subprocess.run(
            [ROOT / "lifegraph", "--core", path, "--json", report],
            check=True,
            stdout=subprocess.PIPE,
            timeout=30,
        )
        return json.loads(report.read_text())


result = analyze(SOURCE)
plan = result["joint_plan"]
assert plan["status"] == "REVIEW" and len(plan["components"]) == 3, plan
assert len(plan["local_borrow"]) == 2 and len(plan["weaken"]) == 1, plan
labels = result["plan"]["labels"]
assert {labels[s].split(" at ")[0] for s in plan["local_borrow"]} == {
    "supported::owner",
    "compatible::copy",
}
assert plan["weaken"][0].endswith("@back")
assert plan["preferred_weak"] == plan["weaken"]
assert len(plan["field_borrow"]) == 1 and plan["field_borrow"][0].endswith("@one")
assert set(plan["excluded"].values()) == {"INVALID", "UNKNOWN"}
assert any("external owner" in row["reason"] for row in plan["rejected"])
assert len(plan["entries"]) == 2

# The cycle keeps a alive without copy. Conversely, copy keeps a alive
# without the back edge. Changing both leaves copy dangling after reset.
result = analyze(CONFLICT)
plan = result["joint_plan"]
assert result["plan"]["borrowed"] and result["field_plan"]["weaken"]
assert plan["status"] == "REVIEW" and bool(plan["weaken"]) != bool(plan["local_borrow"])
assert any(
    row["weaken"]
    and row["local_borrow"]
    and not row["field_borrow"]
    and "access at" in row["reason"]
    for row in plan["rejected"]
), plan

# An unknown consumer that reached the field blocks this declaration.
blocked = analyze(
    SOURCE
    + """
void skipped() {
  auto a=std::make_shared<Ring>();
  auto b=std::make_shared<Ring>();
  b->back=a;
  opaque();
}
"""
)["joint_plan"]
assert not blocked["weaken"] and any(f.endswith("@back") for f in blocked["blocked_fields"])

# Large components fail closed, even when every independent copy looks easy.
large = "#include <memory>\nvoid many(std::shared_ptr<int> p) {\n"
large += "".join(f"auto q{i} = p; *q{i} = {i};\n" for i in range(13))
limited = analyze(large + "}")["joint_plan"]
assert limited["status"] == "NONE" and limited["conditional"], limited
assert limited["components"][0]["trials"] == 0 and not limited["local_borrow"]

print("Combined CFG ownership replay passed")
