"""Whole-project observer review, including definitions outside the CFG subset."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def analyze(source, *opts):
    report = source.parent / ("project.json" if opts else "partial.json")
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", report, *opts],
        capture_output=True,
        check=True,
        timeout=60,
    )
    summary = json.loads(report.read_text())["parameters"]
    rows = summary["parameters"]
    assert summary["review"] == sum(row["status"] == "REVIEW" for row in rows)
    assert summary["blocked"] + summary["review"] == len(rows)
    assert all(row["lifetime"] == "UNPROVEN" for row in rows)
    return {row["name"]: row for row in rows if row["index"] == 0}


with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    client, library = root / "client.cpp", root / "library.cpp"
    (root / "api.hpp").write_text(r"""
#include <memory>
struct Image { int n; int read() const; void change(); };
using P = std::shared_ptr<Image>;
int inspect(const P&);
int relay(P, int);
int cycle(const P&, int);
int sink(P);
int external(P);
""")
    client.write_text(r"""
#include "api.hpp"
int bridge(P p) { return inspect(p); }
int relay(P p, int n) { return n ? cycle(p,n-1) : p->n; }
int calls_sink(P p) { return sink(p); }
int unresolved(P p) { return external(p); }
int raw_read(P p) { return p.get()->n; }
bool null_test(P p) { return p == nullptr; }
bool raw_test(P p) { return p.get() != nullptr; }
int spin(P p) { return spin(p); }
int a(P, int);
int b(P p, int i) { return i ? a(p, i-1) : p->n; }
int a(P p, int i) { return i ? b(p, i-1) : sink(p); }
int forwards_callback(P, void (*)());
Image *raw_return(P p) { return p.get(); }
void store(Image*);
void raw_arg(P p) { store(p.get()); }
int copy(P p) { P q = p; return q->n; }
int capture(P p) { return [p] {return p->n;}(); }
int replace(P& p) { return p->n; }
void reset(P p) { p.reset(); }
int seen(P p) { return p.use_count(); }
int write(P p) { p->change(); return p->n; }
int callback(P p, void (*f)()) { f(); return p->n; }
int forwards_callback(P p, void (*f)()) { return callback(p, f); }
int dispatch(P p, int (*f)(P)) { return f(p); }
int by_pointer(P p) { return p->n; }
auto fp = &by_pointer;
struct Base { virtual int render(P p) { return p->n; } };
struct Holder { P saved; Holder(P p):saved(p){} };
int temporary(P p) { return p->n; }
int consume(P p) { return p->n; }
int sibling(P p, int) { return p->n; }
int member(P p) { return p->n; }
int caller(P p, Holder& h) {
    bridge(p);
    member(h.saved);
    temporary(std::make_shared<Image>());
    sibling(p, (p.reset(), 0));
    return consume(std::move(p));
}
template<class T> struct Ref { T *operator->() const; };
int custom(Ref<Image> p) { return p->n; }
""")
    library.write_text(r"""
#include "api.hpp"
int inspect(const P& p) { return p ? p->n : 0; }
int cycle(const P& p, int n) { return relay(p,n); }
P saved;
int sink(P p) { saved = p; return p->n; }
""")
    partial = analyze(client)
    assert "missing_definition" in partial["bridge"]["reasons"]
    assert "custom" not in partial
    rows = analyze(client, "--with-tu", library, "--shared-type", "Ref")
    for name in ("inspect", "bridge", "relay", "cycle", "raw_read", "custom"):
        assert rows[name]["status"] == "REVIEW", rows[name]
    for name in ("bridge", "null_test", "raw_test"):
        assert rows[name].get("suggestion") == "T*", rows[name]
    assert rows["bridge"]["forwards"][0]["function"] == rows["inspect"]["function"]
    assert rows["inspect"]["passing"] == "const&"
    for name, why in {
        "calls_sink": "blocked_forward",
        "spin": "no_observation",
        "a": "blocked_forward",
        "b": "blocked_forward",
        "forwards_callback": "callee_effect",
        "unresolved": "missing_definition",
        "raw_return": "get_escape",
        "raw_arg": "get_escape",
        "copy": "handle_escape",
        "capture": "capture",
        "replace": "mutable_or_rvalue_reference",
        "reset": "handle_mutation",
        "seen": "handle_operation",
        "write": "mutable_receiver",
        "callback": "indirect_or_virtual_effect",
        "dispatch": "indirect_or_virtual",
        "by_pointer": "address_taken",
        "Base::render": "virtual",
        "Holder::Holder": "handle_escape",
        "temporary": "possible_last_owner",
        "consume": "possible_last_owner_move",
        "sibling": "argument_effect",
        "member": "member_owner",
    }.items():
        assert rows[name]["status"] == "BLOCKED" and why in rows[name]["reasons"], rows[name]
    assert rows["temporary"]["api"] == rows["consume"]["api"] == "OBSERVER"

print("C++ observer parameter checks passed")
