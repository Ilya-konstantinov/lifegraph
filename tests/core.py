"""Public CLI regression checks for the typed core, with genuine Clang CFGs."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLI = ROOT / "lifegraph"
PROJECT = ROOT / "examples/core"


def analyze(*args):
    with tempfile.TemporaryDirectory() as tmp:
        output = Path(tmp) / "report.json"
        subprocess.run([CLI, "--core", *args, "--json", output], check=True, capture_output=True)
        data = json.loads(output.read_text())
        assert data["schema"] == "lifegraph.core.v1"
        return data, {f["name"]: f for f in data["functions"]}


report, rows = analyze("--project", PROJECT)
assert report["units"] == 2 and not report["skipped"]
assert report["entry_scope"] == {"root": "", "definitions": len(rows), "selected": len(rows)}
assert rows["draw"]["status"] == "CONDITIONAL"
assert rows["branch"]["status"] == "MAYBE" and rows["branch"]["paths"] == 2
assert sorted(x["live"] for x in rows["branch"]["observations"]) == [False, True]
assert rows["preview"]["status"] == rows["keep"]["status"] == "LIVE"
plan = report["plan"]
assert plan["replayed"] and plan["status"] == "CHECKED"
assert len(plan["kept"]) == len(plan["borrowed"]) == 1
assert "preview::view" in plan["labels"][plan["borrowed"][0]]
assert "keep::last" in plan["labels"][plan["kept"][0]]
assert any(len(b["successors"]) == 2 for f in report["ir"] for b in f["blocks"])
single, partial = analyze(PROJECT / "client.cpp", "--root", "preview")
assert partial["preview"]["status"] == "UNKNOWN" and not single["plan"]["borrowed"]
joined, entry = analyze(
    PROJECT / "client.cpp", "--with-tu", PROJECT / "library.cpp", "--root", "preview"
)
assert entry["preview"]["status"] == "LIVE" and joined["plan"]["replayed"]
assert joined["entry_scope"] == {"root": "preview", "selected": 1, "definitions": len(rows)}

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "values.cpp"
    source.write_text(r"""
#include <memory>
struct Image { int x; };
template<class T> struct Ref { T *operator->() const; };
void custom(Ref<Image> p) { auto q = p; q->x = 1; }
void observe(Image*);
void noop() {}
void forward_void() { return noop(); }
void opaque() { auto p = std::make_shared<Image>(); auto q = p; observe(q.get()); }
void diamonds(bool f1, bool f2, bool f3, bool f4, bool f5,
              bool f6, bool f7, bool f8, bool f9, bool f10) {
  auto p = new int(0);
  if(f1) *p=1;
  if(f2) *p=2;
  if(f3) *p=3;
  if(f4) *p=4;
  if(f5) *p=5;
  if(f6) *p=6;
  if(f7) *p=7;
  if(f8) *p=8;
  if(f9) *p=9;
  if(f10) *p=10;
  delete p;
}
void repeat(bool again) {
  auto p = new int(0);
  while (again) *p=1;
  delete p;
}
void separate(bool side) {
  auto base = std::make_shared<int>();
  auto a = base;
  auto b = base;
  base.reset();
  if (side) a.reset(); else b.reset();
}
void reuse() {
  auto a = new int(0);
  auto b = new int(0);
  delete a;
  auto c = new int(0);
  delete b;
  delete c;
}
void manual() { auto p = new int(0); *p = 1; delete p; }
void unbalanced() { auto p = new int(0); *p = 1; }
void cycle(bool run) { while (run) { auto p = new int(0); delete p; } }
void guarded(bool stop) {
  auto p = std::make_shared<int>();
  if (stop) p.reset();
  if (p) *p = 1;
}
void moved() { auto p = std::make_unique<int>(); auto q = std::move(p); *q = 1; }
void hidden() { auto p = std::make_shared<int>(); auto q = p; auto n = q.use_count(); }
""")
    raw, rows = analyze(source)
    assert rows["custom"]["status"] == "UNKNOWN"
    assert rows["forward_void"]["status"] == "LIVE"
    assert rows["manual"]["status"] == rows["moved"]["status"] == "LIVE", rows
    layout = rows["reuse"]["placement"]
    assert layout["checked"] and layout["bytes"] == 8 and layout["baseline"] == 12, layout
    assert len(layout["conflicts"]) == 2 and len(set(layout["offsets"].values())) == 2
    assert "placement" not in rows["unbalanced"]
    assert rows["unbalanced"]["status"] == "INVALID"
    assert rows["guarded"]["status"] == "LIVE"
    assert rows["cycle"]["status"] == "LIVE" and rows["cycle"]["merged"]
    for name in ("opaque", "hidden"):
        assert rows[name]["status"] == "UNKNOWN", rows[name]
    assert rows["diamonds"]["merged"] >= 9 and rows["diamonds"]["status"] == "LIVE"
    assert rows["repeat"]["merged"] and rows["repeat"]["status"] == "LIVE"
    assert rows["separate"]["status"] == "LIVE"
    plan = raw["plan"]
    assert plan["replayed"] and not plan["borrowed"]
    assert len(plan["kept"]) == 2 and all([key] in plan["requirements"] for key in plan["kept"])
    custom, rows = analyze(source, "--shared-type", "Ref", "--root", "custom")
    assert rows["custom"]["status"] == "CONDITIONAL", rows
    assert custom["plan"]["replayed"] and len(custom["plan"]["borrowed"]) == 1
    assert (
        subprocess.run([CLI, "--core", source, "--root", "missing"], capture_output=True).returncode
        == 2
    )
print("Typed core: CFG paths, ownership contracts, cross-TU calls, lifetime checks and replay OK")
