"""Compare last-owner cleanup observed in real C++ with typed-core access paths."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <memory>
#include <utility>
#ifdef TRACE
#include <cstdio>
#define LOG(name) std::puts(name)
#else
#define LOG(name)
#endif

// All allocations are value-initialized. Each destructor reads its own scalar
// exactly once, so even repeated invocations would be visible in the report.
struct A { int a; ~A() { int value = a; LOG("A"); } };
struct B { int b; ~B() { int value = b; LOG("B"); } };
struct C { int c; ~C() { int value = c; LOG("C"); } };

struct AB { std::unique_ptr<A> a; std::shared_ptr<B> b; };
struct BA { std::shared_ptr<B> b; std::unique_ptr<A> a; };
struct Outer {
  int outer;
  std::unique_ptr<C> c;
  std::shared_ptr<AB> child;
  ~Outer() { int value = outer; LOG("Outer"); }
};

void forward_fields() {
  auto p = std::make_shared<AB>();
  p->a = std::make_unique<A>();
  p->b = std::make_shared<B>();
  p.reset();
}

void reversed_fields() {
  auto p = std::make_shared<BA>();
  p->a = std::make_unique<A>();
  p->b = std::make_shared<B>();
  p.reset();
}

void nested() {
  auto root = std::make_unique<Outer>();
  auto branch = std::make_shared<AB>();
  root->child = branch;
  root->c = std::make_unique<C>();
  branch->a = std::make_unique<A>();
  branch->b = std::make_shared<B>();
  branch.reset();
}

void delayed_shared() {
  auto p = std::make_unique<AB>();
  auto keep = std::make_shared<B>();
  p->b = keep;
  p->a = std::make_unique<A>();
  auto last = std::move(keep);
  p.reset();
  auto marker = std::make_unique<C>();
  marker.reset();
  last.reset();
}

void transferred_unique() {
  auto p = std::make_shared<AB>();
  auto a = std::make_unique<A>();
  p->a = std::move(a);
  p->b = std::make_shared<B>();
  a.reset();
  auto marker = std::make_shared<C>();
  marker.reset();
}

void replacement() {
  auto p = std::make_shared<AB>();
  p->b = std::make_shared<B>();
  p->a = std::make_unique<A>();
  p->b = std::make_shared<B>();
  auto marker = std::make_unique<C>();
  marker.reset();
}

struct Diamond {
  std::shared_ptr<B> first;
  std::unique_ptr<C> middle;
  std::shared_ptr<AB> last;
};
void diamond() {
  auto root = std::make_shared<Diamond>();
  auto branch = std::make_shared<AB>();
  auto leaf = std::make_shared<B>();
  root->last = branch;
  root->middle = std::make_unique<C>();
  root->first = leaf;
  branch->a = std::make_unique<A>();
  branch->b = leaf;
  branch.reset();
  leaf.reset();
  root.reset();
}

struct DeleteA { void operator()(A* a) const { delete a; } };
void custom_deleter() {
  std::unique_ptr<A, DeleteA> owner(new A());
}
"""

CASES = {
    "forward_fields": ["B", "A"],
    "reversed_fields": ["A", "B"],
    "nested": ["Outer", "B", "A", "C"],
    "delayed_shared": ["A", "C", "B"],
    "transferred_unique": ["C", "B", "A"],
    "replacement": ["B", "C", "B", "A"],
    "diamond": ["A", "C", "B"],
    "custom_deleter": ["A"],
}


def destructor_trace(row):
    trace = []
    for obs in row["observations"]:
        if obs["action"] != "access":
            continue
        # The parent destructor remains on the call path while its fields
        # are released. Count only the innermost destructor's scalar read.
        names = [name.split("::~")[0] for name in obs["path"] if "::~" in name]
        assert names and obs["live"], obs
        trace.append(names[-1])
    return trace


with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    source = directory / "order.cpp"
    source.write_text(PROGRAM)
    driver = directory / "driver.cpp"
    driver.write_text(
        '#include "order.cpp"\nint main() {\n'
        + "".join(f'std::puts("case {name}"); {name}();\n' for name in CASES)
        + "}\n"
    )
    binary = directory / "order"
    subprocess.run(["clang++", "-std=c++20", "-DTRACE", driver, "-o", binary], check=True)
    observed = {}
    for line in subprocess.check_output([binary], text=True).splitlines():
        if line.startswith("case "):
            name = line.split()[1]
            observed[name] = []
        else:
            observed[name].append(line)
    assert observed == CASES, observed

    output = directory / "report.json"
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", output],
        check=True,
        capture_output=True,
    )
    rows = {r["name"]: r for r in json.loads(output.read_text())["functions"]}
    for name, actual in observed.items():
        row = rows[name]
        if name == "custom_deleter":
            assert row["status"] == "UNKNOWN", row
            print(name, actual, "UNKNOWN", row["reason"])
            continue
        assert row["status"] == "LIVE" and row["paths"] == 1, row
        modeled = destructor_trace(row)
        assert modeled == actual, (name, modeled, actual, row)
        print(name, actual, "matches C++")
