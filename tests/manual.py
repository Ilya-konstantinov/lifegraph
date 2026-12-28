"""Raw member lifecycle observations are independent of typed CFG coverage."""

import json
import subprocess
import tempfile
from pathlib import Path

CLI = Path(__file__).resolve().parents[1] / "lifegraph"
HEADER = """
struct Item { int x; Item *child; };
class Builder {
  Item *rep_;
 public:
  Builder();
  ~Builder();
  Builder(const Builder &) = delete;
  Builder &operator=(const Builder &) = delete;
  int read() const { Item *r = rep_; return r->x; }
};
"""
SOURCE = """
Builder::Builder() : rep_(new Item{}) {}
Builder::~Builder() { delete rep_->child; delete rep_; }

#define NC(C) C(const C &) = delete; C &operator=(const C &) = delete;
class Array {
  int *p = new int[5];
 public:
  NC(Array)
  Array() {}
  ~Array() { if (p) { delete[] p; } }
};
class Interior {
  int *p = new int[2];
  int *cursor;
 public:
  NC(Interior)
  Interior() { cursor = &p[1]; }
  ~Interior() { delete[] p; }
};
class Body {
  Item *p;
 public:
  NC(Body)
  Body() { p = new Item; }
  ~Body() { delete p; }
};
class Copy {
  Item *p;
 public:
  Copy() : p(new Item) {}
  ~Copy() { delete p; }
};
class Transfer {
  Item *p;
 public:
  NC(Transfer)
  Transfer() : p(new Item) {}
  Transfer(Transfer &&o) : p(o.p) { o.p = nullptr; }
  ~Transfer() { delete p; }
};
class Alias {
  Item *p;
 public:
  NC(Alias)
  Alias() : p(new Item) {}
  ~Alias() { delete p; }
  Item *get() { auto *tmp = p; return tmp; }
};
class Conditional {
  Item *p;
  bool active;
 public:
  NC(Conditional)
  Conditional(bool b) : p(new Item), active(b) {}
  ~Conditional() { if (active) delete p; }
};
class Bypass {
  Item *p;
 public:
  NC(Bypass)
  Bypass() : p(new Item) {}
  ~Bypass() { if (p->x) return; delete p; }
};
class Wrong {
  int *p;
 public:
  NC(Wrong)
  Wrong() : p(new int[2]) {}
  ~Wrong() { delete p; }
};
class Overwrite {
  Item *p;
 public:
  NC(Overwrite)
  Overwrite() : p(new Item) {}
  Overwrite(Item *q) : p(q) {}
  ~Overwrite() { delete p; }
  void reset() { delete p; p = new Item; }
};
class Indirect {
  Item *p;
 public:
  NC(Indirect)
  Indirect() : p(new Item) {}
  ~Indirect() { auto *tmp = p; delete tmp; }
};
class Missing {
  Item *p;
 public:
  NC(Missing)
  Missing() : p(new Item) {}
  ~Missing() { delete p; }
  void update();
};
struct Exposed {
  NC(Exposed)
  Item *p;
  Exposed() : p(new Item) {}
  ~Exposed() { delete p; }
};
class Escape {
  Item *p;
 public:
  NC(Escape)
  Escape() : p(new Item) {}
  ~Escape() { delete p; }
  void use(void (*sink)(Item **)) { sink(&p); }
};
class Client { Item *view; public: Client(Item *q) : view(q) {} };
"""


def check(rows):
    by_name = {r["name"]: r for r in rows}
    assert "Client::view" not in by_name
    assert {r["name"] for r in rows if r["status"] == "REVIEW"} == {
        "Builder::rep_",
        "Array::p",
        "Body::p",
    }, {r["name"]: r["barriers"] for r in rows}
    builder = by_name["Builder::rep_"]
    assert builder["field"] and builder["proposal"] and builder["assumptions"]
    assert builder["copy_move"]["copy_ctor"] == "deleted"
    assert builder["copy_move"]["move_ctor"] == "suppressed"
    assert builder["allocations"] == ["new"] and builder["releases"] == ["delete"]
    events = builder["events"]
    assert sum(e["kind"] == "release" for e in events) == 1
    assert {events[i]["kind"] for i in builder["lifecycle_event_indices"]} == {"init", "release"}
    assert any(e["via"] == "local:r" and e["kind"] == "dereference" for e in events)
    assert all(e["method"] and e["location"] for e in events)
    assert any(e["path"] == "nonnull_guard" for e in by_name["Array::p"]["events"])
    for name, reason in {
        "Interior": "element_address_taken",
        "Copy": "copy_ctor_unresolved",
        "Transfer": "move_ctor_unresolved",
        "Alias": "possible_escape",
        "Conditional": "release_path_unresolved",
        "Bypass": "release_path_unresolved",
        "Wrong": "allocation_release_mismatch",
        "Overwrite": "reassignment",
        "Indirect": "indirect_release",
        "Missing": "missing_definition",
        "Exposed": "exposed_field",
        "Escape": "possible_escape",
    }.items():
        row = by_name[name + "::p"]
        assert row["status"] == "BLOCKED" and row["proposal"] is None
        assert reason in row["barriers"], row
    assert "constructor_without_new" in by_name["Overwrite::p"]["barriers"]
    assert "release_outside_destructor" in by_name["Overwrite::p"]["barriers"]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "builder.hpp").write_text(HEADER)
        source = root / "builder.cpp"
        source.write_text('#include "builder.hpp"\n' + SOURCE)
        extra = root / "extra.cpp"
        extra.write_text('#include "builder.hpp"\nvoid MissingPlaceholder() {}\n')
        output = root / "report.json"
        subprocess.run(
            [CLI, "--core", source, "--with-tu", extra, "--json", output],
            check=True,
            capture_output=True,
        )
        check(json.loads(output.read_text())["manual"])
