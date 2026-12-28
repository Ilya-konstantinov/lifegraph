"""Unique ownership moves, lifetime propagation and field borrow plans."""
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
struct N {std::unique_ptr<N> next; int x{};};
std::unique_ptr<N> pass(std::unique_ptr<N> p){ return p; }
void use(std::unique_ptr<N> p){ p->x++; }
void amb(std::unique_ptr<N>,N*);
void check(){
 auto p=std::make_unique<N>();
 auto q=std::make_unique<N>();
 auto r=q.get();
 p->next=std::move(q);
 auto raw=p->next.get();
 p->next->x++;
 if(p->next) p->next->x++;
 auto moved=std::move(p->next);
 r->x++;
 pass(std::move(moved))->x++;
 p->next=std::make_unique<N>();
 p->next.reset();
 use(std::move(p));
}
void after_call(){auto p=std::make_unique<N>(); auto r=p.get(); use(std::move(p)); r->x=1;}
void after_move(){auto p=std::make_unique<N>(); auto q=std::make_unique<N>(); p->next=std::move(q); q->x=1;}
void reject(){ auto p=std::make_unique<N>(); amb(std::move(p),p.get()); }
void reject2(){auto p=std::make_unique<N>();p->next->next=std::move(p->next);}
struct Link { std::shared_ptr<Link> child; std::shared_ptr<Link> parent; int x; };
void chain(){
 auto a=std::make_shared<Link>();
 auto b=std::make_shared<Link>();
 a->child=b;
 b->parent=a;
 b.reset();
 a->child->parent->x=3;
}
"""
CONFLICT = r"""
void escape(){
 auto b=std::make_shared<Link>();
 auto a=std::make_shared<Link>();
 b->parent=a;
 a.reset();
 b->parent->x=1;
}
"""


def analyze(text):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "transfer.cpp"
        path.write_text(text)
        out = Path(tmp) / "report.json"
        subprocess.run(
            [ROOT / "lifegraph", "--core", path, "--json", out], capture_output=True, check=True
        )
        data = json.loads(out.read_text())
        return data["borrow_plan"], {row["name"]: row for row in data["functions"]}


plan, rows = analyze(SOURCE)
assert rows["check"]["status"] == "LIVE", rows["check"]
for name in ("after_move", "after_call"):
    assert rows[name]["status"] == "INVALID", rows[name]
for name in ("reject", "reject2"):
    assert rows[name]["status"] == "UNKNOWN", rows[name]
assert plan["status"] == "REVIEW" and len(plan["borrow"]) == 1, plan
assert plan["borrow"][0].endswith("@parent"), plan
plan, _ = analyze(SOURCE + CONFLICT)
assert not plan["borrow"] and plan["status"] == "UNKNOWN", plan
print("Unique field moves, argument transfer and simultaneous field borrows OK")

# Fifteen independent edits exceed the per-component enumeration limit together.
many = "#include <memory>\n" + "\n".join(
    f"""struct Field{i} {{ std::shared_ptr<Field{i}> link; }};
    void pair{i}() {{
      auto target=std::make_shared<Field{i}>();
      auto source=std::make_shared<Field{i}>();
      source->link=target;
    }}"""
    for i in range(15)
)
plan, _ = analyze(many)
assert len(plan["borrow"]) == 15 and not plan["unresolved"], plan

connected = "#include <memory>\nstruct Group { " + "".join(
    f"std::shared_ptr<Group> f{i};" for i in range(13)
) + "}; void wide(){auto a=std::make_shared<Group>(); auto b=std::make_shared<Group>();"
connected += "".join(f"b->f{i}=a;" for i in range(13)) + "}"
plan, _ = analyze(connected)
assert len(plan["unresolved"]) == 13 and not plan["borrow"], plan
assert set(plan["blocked"].values()) == {"more than 12 connected fields"}, plan
