"""Owner counts at materialization, intermediate releases and CFG joins."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
struct A { std::shared_ptr<int> child; };
void take(std::shared_ptr<A> parent, std::shared_ptr<int> arg) {
  auto last = arg;
  parent->child.reset();
  arg.reset();
  *last = 1;
}
void root(){
  auto p = std::make_shared<A>();
  p->child = std::make_shared<int>();
  take(p, p->child);
}
void backed_by_field(){
  auto p = std::make_shared<A>();
  auto x = std::make_shared<int>();
  p->child = x;
  auto local = x;
  x.reset();
  *local = 1;
}
void const_branch() {
  auto x = std::make_shared<int>();
  auto last = x;
  const auto a = std::make_shared<int>();
  auto b = std::move(a);
  if (a) x.reset();
  *last = 1;
}
void const_assign() {
  auto x = std::make_shared<int>();
  auto last = x;
  const auto a = std::make_shared<int>();
  std::shared_ptr<int> b;
  b = std::move(a);
  if (a) x.reset();
  *last = 1;
}
struct N { int n; std::shared_ptr<N> next; };
void cycle() {
  auto a=std::make_shared<N>();
  a->next=a;
}
void inner() {
  auto a=std::make_shared<N>();
  {
    auto b=std::make_shared<N>();
    a->next=b;
  }
  a->next.reset();
}
void self_move() {
  auto a=std::make_shared<N>();
  a->next=std::move(a);
}
void move_from_field() {
  auto a=std::make_shared<N>();
  a->next=std::make_shared<N>();
  auto x=std::move(a->next);
  x->n=1;
  if (a->next) {
    std::shared_ptr<N> bad;
    bad->n=2;
  }
}
void hidden(bool flag) {
  auto a=std::make_shared<N>();
  auto b=std::make_shared<N>();
  if(flag) return;
  a->next=b;
}
"""


def run(*opts):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "semantics.cpp"
        path.write_text(SOURCE)
        output = path.with_suffix(".json")
        subprocess.run(
            [ROOT / "lifegraph", "--core", path, "--json", output, *opts],
            capture_output=True,
            check=True,
        )
        return json.loads(output.read_text())


# Isolate take from its standalone UNKNOWN entry. A fictitious caller pin
# could otherwise go unnoticed when blocked entries veto the same edit.
root = run("--root", "root")
assert root["functions"][0]["status"] == "LIVE", root["functions"]
assert root["plan"]["kept"] and not root["plan"]["borrowed"], root["plan"]

data = run()
rows = {f["name"]: f for f in data["functions"]}
for name in ("self_move", "move_from_field", "const_assign", "const_branch", "inner"):
    assert rows[name]["status"] == "LIVE", rows[name]
plan = data["plan"]
borrowed = [plan["labels"][key] for key in plan["borrowed"]]
assert any("backed_by_field::local" in label for label in borrowed), plan
assert not any("::last " in label for label in borrowed), plan
for name in ("const_branch", "const_assign"):
    assert any(f"{name}::last " in plan["labels"][key] for key in plan["kept"]), plan
assert not data["field_plan"]["weaken"], data["field_plan"]
assert "inner" in data["field_plan"]["rejected_entry"], data["field_plan"]
graphs = [s for s in data["graph"]["snapshots"] if s["function"] == rows["hidden"]["id"]]
assert sorted(len(s["edges"]) for s in graphs) == [0, 1], graphs
print("Const copies, call arguments, field owners and intermediate release checkpoints OK")
