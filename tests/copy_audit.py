"""Shared local copies are review evidence, separate from the checked IR plan."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def audit(path, *args):
    with tempfile.TemporaryDirectory() as temp:
        output = Path(temp) / "audit.json"
        subprocess.run(
            [ROOT / "lifegraph", "--core", path, *args, "--json", output],
            stdout=subprocess.PIPE,
            check=True,
            timeout=60,
        )
        result = json.loads(output.read_text())["copy_audit"]
        rows = result["copies"]
        assert result["review"] == sum(row["status"] == "REVIEW" for row in rows)
        assert result["review"] + result["blocked"] == len(rows)
        assert all(row["lifetime"] == "UNPROVEN" for row in rows)
        return rows


with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "copies.cpp"
    source.write_text(r"""
#include <algorithm>
#include <functional>
#include <memory>
#include <vector>
struct Obj { int n; virtual ~Obj()=default; };
struct Derived : Obj {};
using P = std::shared_ptr<Obj>;
using V = std::vector<P>;
struct Mesh { V mat; };
void mutate();
void store(Obj*);
void consume(P);
// Unicode before the candidate catches character-vs-byte offsets. Проверка.
int element(Mesh *mesh, int m) {
    const P p = mesh->mat[m];
    return p ? p.get()->n : 0;
}
#define COPY(x,p) auto x=p
int macro(P p) {
    COPY(x,p);
    return x->n;
}
int assign(V& v) { P x; x = v.front(); return x->n; }
int range(V& v) { int n = 0; for(auto x : v) n += x->n; return n; }
int casted(P v) { auto x = std::dynamic_pointer_cast<Derived>(v); return x ? x->n : 0; }
int mutation(V& v) { auto p = v.back(); v.clear(); return p->n; }
int alias(V& v) { auto& a = v; auto p = v.back(); a.clear(); return p->n; }
int callback(P p, std::function<void()> f) { auto x=p; f(); return x->n; }
int weak(P p, std::weak_ptr<Obj> w) { auto x=p; return w.expired() ? 0 : x->n; }
int drop(P p) { auto x=p; p.reset(); return x->n; }
int moved(P p) { auto x=p; consume(std::move(p)); return x->n; }
int count(P p) { auto x=p; return x.use_count(); }
int other(P p) { auto x=p; return x->n + p.use_count(); }
int escape(P p) { auto x=p; store(x.get()); return x->n; }
int send(P p) { auto x=p; consume(std::move(x)); return 1; }
int transfer(P p) { auto x=std::move(p); return x->n; }
int capture(P p) { auto x=p; return [x]{return x->n;}(); }
int unknown(P p) { auto x=p; mutate(); return x->n; }
int after(V& v) { int n; { auto x=v.at(0); n=x->n; } v.clear(); return n; }
void append(Mesh* mesh, V& out) {
    P mat=mesh->mat[0];
    if (std::find(out.begin(),out.end(),mat)==out.end()) out.push_back(mat);
}
void self(V& out) { P mat=out[0]; out.push_back(mat); }
template<class T> struct Ref { T *operator->() const; };
int custom(Ref<Obj> v) { auto x=v; return x->n; }
""")
    assert not any(row["name"] == "custom" for row in audit(source))
    rows = {row["name"]: row for row in audit(source, "--shared-type", "Ref")}
    for name in ("element", "range", "casted", "custom", "assign", "after"):
        assert rows[name]["status"] == "REVIEW", rows[name]
    assert rows["range"]["origin"] == "range"
    assert rows["casted"]["origin"] == "dynamic_pointer_cast"
    for name, why in {
        "mutation": "source_mutation",
        "alias": "source_mutation",
        "callback": "callback_effect",
        "weak": "owner_count_observed",
        "drop": "source_mutation",
        "moved": "source_move",
        "count": "owner_count",
        "other": "owner_count_observed",
        "escape": "get_escape",
        "send": "move",
        "transfer": "move_source",
        "capture": "capture",
        "unknown": "unknown_call_effect",
        "self": "source_mutation",
    }.items():
        assert rows[name]["status"] == "BLOCKED" and why in rows[name]["reasons"], rows[name]
    assert rows["unknown"]["api"] == "OBSERVER"
    assert rows["append"]["status"] == "BLOCKED"
    assert rows["append"]["handle_reference"]["status"] == "REVIEW"
    assert "handle_reference" not in rows["self"]
    for name in ("macro", "assign", "casted", "custom", "mutation"):
        assert "edit" not in rows[name], rows[name]
    for name, declaration in {
        "element": b"const P p = mesh->mat[m];",
        "range": b"auto x",
        "append": b"P mat=mesh->mat[0];",
    }.items():
        edit = rows[name]["edit"]
        assert Path(edit["file"]) == source.resolve()
        assert source.read_bytes()[edit["start"] : edit["end"]] == declaration

print("C++ shared copy review checks passed")
