"""Nonvirtual base lifetimes, field identity and ordering of member releases."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <memory>
#include <string>
#include <vector>

struct Base {
  int *data;
  Base() : data(new int(0)) {}
  ~Base() { delete data; }
  int *get() const { return data; }
};
struct Middle : Base {
  int *data;
  Middle() : data(new int(1)) {}
  ~Middle() { delete data; }
};
struct Leaf : Middle {};
void shadowed() {
  Leaf obj;
  *obj.get() = 2;
  *obj.data = 3;
}
void braced_leaf() { Leaf obj{}; *obj.get() = 3; }
void escaped() {
  int *p = nullptr;
  { Leaf obj; p = obj.get(); }
  *p = 1;
}

struct Probe {
  int *view;
  explicit Probe(int *p) : view(p) { *view = 1; }
  ~Probe() { *view = 2; }
};
struct Owner : Probe {
  std::shared_ptr<int> keep;
  explicit Owner(std::shared_ptr<int> p) : Probe(p.get()), keep(std::move(p)) {}
  ~Owner() { *view = 3; }
};
struct Implicit : Probe {
  std::shared_ptr<int> keep;
  explicit Implicit(std::shared_ptr<int> p) : Probe(p.get()), keep(std::move(p)) {}
};
void alive() { auto p = std::make_shared<int>(); Owner d(p); }
void released() { auto p = std::make_shared<int>(); Owner d(p); p.reset(); }
void implicit_release() { auto p = std::make_shared<int>(); Implicit d(p); p.reset(); }
void null_ctor() { std::shared_ptr<int> p; Owner d(p); }

struct Plain { int value; };
struct Metadata : Plain {
  std::string name;
  std::vector<int> data;
  Metadata() { value = 2; }
};
void metadata() { Metadata m; m.value = 3; }

struct Raw { int *p; };
struct Unset : Raw { Unset() {} };
void uninitialized() { Unset d; }
struct Left : Plain {};
struct Right : Plain {};
struct Both : Left, Right { Both() {} };
struct Virtual : virtual Plain { Virtual() {} };
union Variant { int *p; int v; Variant() : v(0) {} };
void ambiguous() { Both d; }
void virtual_base() { Virtual d; }
void union_member() { Variant d; }
"""

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "bases.cpp"
    output = Path(tmp) / "report.json"
    source.write_text(PROGRAM)
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", output],
        check=True,
        capture_output=True,
    )
    report = json.loads(output.read_text())
    rows = {r["name"]: r for r in report["functions"]}
    for name in ("shadowed", "braced_leaf", "alive", "metadata"):
        assert rows[name]["status"] == "LIVE", rows[name]
    for name in ("released", "implicit_release", "null_ctor", "escaped"):
        assert rows[name]["status"] == "INVALID", rows[name]
    for name in ("uninitialized", "ambiguous", "virtual_base", "union_member"):
        assert rows[name]["status"] == "UNKNOWN", rows[name]

    deleted = [x for x in rows["shadowed"]["observations"] if x["action"] == "delete"]
    assert len(deleted) == 2 and deleted[0]["object"] != deleted[1]["object"], deleted
    assert "Middle::~Middle" in deleted[0]["path"] and "Base::~Base" in deleted[1]["path"]
    for name in ("released", "implicit_release"):
        assert "Probe::~Probe" in rows[name]["observations"][-1]["path"], rows[name]
    assert "Probe::Probe" in rows["null_ctor"]["observations"][-1]["path"]

print("Base constructors, distinct hidden fields and destructor order OK")
