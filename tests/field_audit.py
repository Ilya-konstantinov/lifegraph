"""Whole-project field review is independent of root filtering and CFG success."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "python"))
from lifegraph.cli import system_flags  # noqa: E402

CORE = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build/lifegraph-core"


def run(directory, files, contracts=(), root=""):
    flags = ["-x", "c++", "-std=c++20", *system_flags()]
    request = {
        "units": [
            {"source": str(directory / f), "directory": str(directory), "flags": flags}
            for f in files
        ],
        "skipped": ["legacy.c"],
        "root": root,
        "shared_types": list(contracts),
    }
    proc = subprocess.run(
        [CORE], input=json.dumps(request), capture_output=True, text=True, timeout=60, check=True
    )
    return json.loads(proc.stdout)


with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    (directory / "fields.hpp").write_text(r"""
#pragma once
#include <memory>
template<class T> struct Wrapper { T *operator->() const; };
struct Element {
  std::shared_ptr<Element> east, west;
  Element *raw;
  Wrapper<Element> opaque;
};
void forward(std::shared_ptr<Element>&);
template<class T> void update(T &x) { forward(x.west); }
inline void walk(std::shared_ptr<Element> i) {
  while (i) i = i->east;
}
struct Solo { std::shared_ptr<Solo> self; };
struct Other { std::shared_ptr<Element> west; };
""")
    (directory / "user.cpp").write_text(r"""
#include "fields.hpp"
void external(std::shared_ptr<Element>&);
void unknown(Element &x) {
  update(x);
  forward(x.east);
  external(x.east);
  x.raw = nullptr;
}
void cycle() {
  auto a = std::make_shared<Solo>();
  a->self = a;
}
""")
    (directory / "defs.cpp").write_text(r"""
#include "fields.hpp"
template<class T> void fill(std::shared_ptr<T>& dest) { dest.reset(); }
void forward(std::shared_ptr<Element>& output) { fill(output); }
""")
    result = run(directory, ["user.cpp", "defs.cpp"])
    audit = result["field_audit"]
    assert audit["partial_input"] and audit["status"] == "REVIEW"
    assert any(f["name"] == "unknown" and f["status"] == "UNKNOWN" for f in result["functions"])
    candidates = {c["name"]: c for c in audit["candidates"]}
    assert "Element::opaque" not in candidates
    assert all(not c["edit_authorized"] for c in candidates.values())
    west = candidates["Element::west"]
    east = candidates["Element::east"]
    assert west["type_cycle"] and not west["instance_cycle"] and not west["breaks_type_component"]
    assert east["field"] in west["symmetric_fields"]
    assert west["same_mutable_parameter"] == west["traversed_peers"] == [east["field"]]
    assert west["review_basis"] == "peer_traversal_only"
    assert not west["direct_read"]
    assert not west["traversal"] and east["traversal"]
    assert "external_effect" in east["risks"]
    assert west["observed_write"] and "mutable_reference" in west["risks"]
    assert any(
        u["kind"] == "reset" and "defs.cpp:" in u["location"] for u in west["reference_effects"]
    )
    fields = audit["fields"]
    uses = fields[east["field"]]["uses"]
    assert len([u for u in uses if u["kind"] == "loop_step"]) == 1
    assert not fields[candidates["Other::west"]["field"]]["uses"]
    assert not candidates["Other::west"]["type_cycle"]
    assert any(
        u["kind"] == "write_null" for k in west["symmetric_fields"] for u in fields[k]["uses"]
    )
    solo = candidates["Solo::self"]
    assert solo["instance_cycle"] and solo["instance_witnesses"] and solo["breaks_type_component"]
    partial = run(directory, ["user.cpp"], ["Wrapper"], "cycle")["field_audit"]
    limited = {c["name"]: c for c in partial["candidates"]}
    assert "Element::opaque" in limited
    assert "external_effect" in limited["Element::west"]["risks"]
    assert limited["Element::east"]["traversal"]

print("field audit across translation units, unknown CFGs and templates passed")
