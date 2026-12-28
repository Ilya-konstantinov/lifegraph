"""A cycle cut must preserve other calls using the same declaration."""
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
#include <vector>
struct Base { int* p; Base():p(nullptr){} virtual ~Base()=default; };
struct Node : Base {
  int value;
  std::shared_ptr<Node> child, parent;
  void set(std::shared_ptr<Node> x) { child=x; }
  std::shared_ptr<Node> read() { return child; }
};
void ring() {
  auto a=std::make_shared<Node>();
  auto b=std::make_shared<Node>();
  a->set(b);
  b->parent=a;
  b.reset();
  auto c=a->read();
  c->value=1;
}
void pool(){
  std::vector<std::shared_ptr<Node>> v;
  auto a=std::make_shared<Node>();
  v.push_back(a);
  auto raw=v.back().get();
  a.reset();
  raw->value=3;
  v.pop_back();
  raw->value=2;
}
void projected(){
  auto a=std::make_shared<Node>();
  std::shared_ptr<int> x(a,&a->value);
  a.reset();
  *x=5;
}
void independent(){
  auto a=std::make_shared<Node>();
  auto b=std::make_shared<Node>();
  std::shared_ptr<int> x(a,&b->value);
  b.reset();
  *x=1;
}
void nullalias(){
  auto a=std::make_shared<Node>();
  auto view=a.get();
  std::shared_ptr<Node> x(a,nullptr);
  a.reset();
  view->value=1;
}
void repeated(Node *a) {
  auto x=a->child;
  if(x) {
    auto y=a->child;
    y->value=3;
  }
}
void needs_child(Node *a) { auto x=a->child; x->value=4; }
"""
CONFLICT = r"""
void needs_parent() {
  auto a=std::make_shared<Node>();
  auto b=std::make_shared<Node>();
  b->parent=a;
  auto view=a.get();
  a.reset();
  view->value=1;
}
"""


def analyze(text, *args):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "fields.cpp"
        path.write_text(text)
        out = Path(tmp) / "report.json"
        subprocess.run(
            [ROOT / "lifegraph", "--core", path, "--json", out, *args],
            capture_output=True,
            check=True,
        )
        data = json.loads(out.read_text())
        return data["field_plan"], {row["name"]: row for row in data["functions"]}


plan, rows = analyze(SOURCE)
assert plan["status"] == "REVIEW" and len(plan["weaken"]) == 1, plan
assert plan["weaken"][0].endswith("@parent"), plan
for name in ("ring", "projected", "nullalias"):
    assert rows[name]["status"] == "LIVE", rows[name]
assert rows["independent"]["status"] == "INVALID"
assert rows["pool"]["status"] == "INVALID"
assert rows["repeated"]["status"] == "CONDITIONAL"
assert rows["needs_child"]["status"] == "MAYBE"
assert len(rows["needs_child"]["nonnull_suffices"]) == 1
assert any("@value" in t for ids in rows["projected"]["points_to"].values() for t in ids)
conflict, _ = analyze(SOURCE + CONFLICT)
assert conflict["status"] == "UNKNOWN" and not conflict["weaken"], conflict
assert conflict["rejected_entry"]
print("Shared field replay, conflicting consumers, subobjects and conditional input checks OK")
