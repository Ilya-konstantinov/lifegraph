"""Synthetic constructor/destructor pairs share state without changing real entries."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <memory>
struct Page {
  int *data;
  Page() : data(new int(0)) {}
  ~Page() { delete data; }
};
struct Leak {
  int *data;
  Leak() : data(new int(0)) {}
  ~Leak() {}
};
struct Twice {
  int *data;
  Twice() : data(new int(0)) {}
  ~Twice() { delete data; delete data; }
};
struct Partial {
  int *data;
  Partial() : data(new int(0)) {}
  ~Partial() { if (*data) delete data; }
};
struct Borrowed {
  int *data;
  Borrowed(const std::shared_ptr<int>& p) : data(p.get()) {}
  ~Borrowed() { *data = 1; }
};
struct Consumed {
  int *data;
  Consumed(std::shared_ptr<int> p) : data(p.get()) {}
  ~Consumed() { *data = 1; }
};
struct Missing { Missing() {} ~Missing(); };
void opaque();
struct Opaque { Opaque() {} ~Opaque() { opaque(); } };
struct Overload { Overload() {} Overload(int) {} ~Overload() {} };
void regular() {}
"""


def analyze(directory, *args):
    output = directory / "report.json"
    subprocess.run(
        [ROOT / "lifegraph", "--core", *args, "--json", output],
        check=True,
        capture_output=True,
    )
    report = json.loads(output.read_text())
    output.unlink()
    cycles = report["lifecycle"]
    assert cycles["synthetic"] is True
    assert sum(cycles["counts"].values()) == len(cycles["scenarios"])
    assert cycles["runs"] == sum(row["executed"] for row in cycles["scenarios"])
    ir = {f["id"]: f for f in report["ir"]}
    for row in cycles["scenarios"]:
        assert row["synthetic"] is True
        assert ir[row["constructor"]]["record"] == row["record"]
        if row["destructor"]:
            assert ir[row["destructor"]]["record"] == row["record"]
    assert all(not f["id"].startswith("synthetic:") for f in report["functions"] + report["ir"])
    return report["functions"], cycles["scenarios"]


with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    source = directory / "case.cpp"
    source.write_text(PROGRAM)
    entries, scenarios = analyze(directory, source)
    rows = {r["name"]: r for r in scenarios}
    assert rows["Page::Page"]["status"] == "LIVE", rows["Page::Page"]
    assert next(f for f in entries if f["name"] == "Page::Page")["status"] == "UNKNOWN"
    assert any(o["action"] == "delete" and o["live"] for o in rows["Page::Page"]["observations"])
    assert rows["Leak::Leak"]["status"] == "INVALID"
    assert "unreleased allocation" in rows["Leak::Leak"]["reason"]
    assert rows["Twice::Twice"]["status"] == "INVALID"
    assert rows["Partial::Partial"]["status"] == "MAYBE"
    assert rows["Borrowed::Borrowed"]["status"] == "CONDITIONAL"
    assert rows["Consumed::Consumed"]["status"] == "INVALID"
    assert rows["Opaque::Opaque"]["status"] == "UNKNOWN"
    assert rows["Missing::Missing"]["status"] == "UNKNOWN"
    assert rows["Missing::Missing"]["destructor"] is None
    assert not rows["Missing::Missing"]["executed"]
    overloads = [r for r in scenarios if r["name"] == "Overload::Overload"]
    assert len({r["constructor"] for r in overloads}) == 2
    assert len({r["destructor"] for r in overloads}) == 1
    assert all(r["status"] == "LIVE" for r in overloads)
    entries, scenarios = analyze(directory, source, "--root", "Page::Page")
    assert len(entries) == len(scenarios) == 1 and scenarios[0]["status"] == "LIVE"
    assert analyze(directory, source, "--root", "regular")[1] == []

    (directory / "common.hpp").write_text(r"""
struct Split { int *p; Split(); ~Split(); };
struct Different {
  int *p;
  Different()
#ifdef FREE_STORAGE
      : p(new int(0)) {}
#else
      : p(nullptr) {}
#endif
  ~Different() { delete p; }
};
struct Conflict {
  int *p;
  Conflict() : p(new int(0)) {}
  ~Conflict() {
#ifdef FREE_STORAGE
    delete p;
#endif
  }
};
""")
    a = directory / "a.cpp"
    b = directory / "b.cpp"
    a.write_text('#define FREE_STORAGE\n#include "common.hpp"\nSplit::Split():p(new int(0)){}')
    b.write_text('#include "common.hpp"\nSplit::~Split(){delete p;}')
    _, scenarios = analyze(directory, a, "--with-tu", b)
    rows = {r["name"]: r for r in scenarios}
    assert rows["Split::Split"]["status"] == "LIVE", rows
    conflict = rows["Conflict::Conflict"]
    assert conflict["status"] == "UNKNOWN" and not conflict["executed"], conflict
    assert "conflicting destructor" in conflict["reason"], conflict
    conflict = rows["Different::Different"]
    assert conflict["status"] == "UNKNOWN" and not conflict["executed"], conflict
    assert "conflicting constructor" in conflict["reason"], conflict

    source.write_text("\n".join(f"struct A{i} {{ A{i}() {{}} ~A{i}() {{}} }};" for i in range(513)))
    _, scenarios = analyze(directory, source)
    assert len(scenarios) == 513 and sum(row["executed"] for row in scenarios) == 512
    assert scenarios[-1]["status"] == "UNKNOWN" and "budget" in scenarios[-1]["reason"]

print("Synthetic lifecycles, handle transfers, root scope and cross-TU conflicts OK")
