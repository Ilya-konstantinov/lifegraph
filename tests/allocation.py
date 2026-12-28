"""Typed C++ allocations, normal-path cleanup and final-owner execution."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# This is a static-analysis fixture. Only the analyzer is run.
SOURCE = r"""
#include <memory>
struct Image {
  int x;
};
struct Page {
  Image *data;
  Page() : data(new Image{}) {}
  ~Page() { delete data; }
};
struct Bag {
  std::shared_ptr<Image> image;
  explicit Bag(std::shared_ptr<Image> arg) : image(std::move(arg)) {}
};
struct Object {
  Image *raw;
};
void manual() {
  auto p = new Page;
  p->data->x = 1;
  delete p;
}
void manual_drop() {
  auto p = new Page;
  auto q = p->data;
  delete p;
  q->x = 1;
}
void manual_empty() {
  Page *p = nullptr;
  delete p;
}
void arr(int n) {
  auto p = new int[n]{};
  p[0] = 1;
  int x = p[1];
  delete[] p;
}
void mismatch() {
  auto p = new int[4];
  delete p;
}
void inverse() {
  auto p = new int;
  delete[] p;
}
void old_array() {
  auto p = new int[10];
  delete[] p;
  p[0] = 2;
}
void managed() {
  std::shared_ptr<Image> p(new Image{});
  auto q = p;
  q->x = 1;
}
void separate() {
  std::shared_ptr<Image> p(new Image{});
  std::weak_ptr<Image> w = p;
  p.reset();
}
void together() {
  auto p = std::make_shared<Image>();
  std::weak_ptr<Image> w = p;
  p.reset();
}
void acquired() {
  auto i = std::make_shared<Image>();
  std::shared_ptr<Bag> b(new Bag(i));
  i.reset();
  b->image->x = 2;
}
void uniqueArray() {
  auto a = std::make_unique<int[]>(7);
  a[2] = 1;
}
void sharedArray() {
  auto a = std::make_shared<int[]>(7);
  a[2] = 1;
}
void sharedRelease() {
  std::shared_ptr<int[]> a(new int[7]);
  auto p = a.get();
  a.reset();
  p[1] = 0;
}
void undefined() {
  auto p = new Object;
  auto q = p->raw;
  q->x = 1;
  delete p;
}
void initialized() {
  auto p = new Object{};
  auto q = p->raw;
  q->x = 1;
  delete p;
}
void uninitialized() {
  Image *p;
  p->x = 1;
}
void assigned() {
  Image *p;
  p = new Image;
  p->x = 1;
  delete p;
}
void dependent() {
  int i = 0;
  auto p = new int[10];
  p[i++] = 2;
  delete[] p;
}
void placement(void *ptr) {
  auto x = new (ptr) Image{};
  x->x = 2;
}
void custom() { std::shared_ptr<Page> p(new Page); }
void constructed() {
  auto i = std::make_shared<Image>();
  auto b = std::make_shared<Bag>(i);
  i.reset();
  b->image->x = 2;
}
struct Audit {
  Image *raw;
  explicit Audit(Image *p) : raw(p) {}
  ~Audit() { raw->x = 1; }
};
void good() {
  auto q = std::make_shared<Image>();
  auto p = std::make_shared<Audit>(q.get());
  p.reset();
  q.reset();
}
void bad() {
  auto q = std::make_shared<Image>();
  auto p = std::make_shared<Audit>(q.get());
  q.reset();
  p.reset();
}
void last() {
  auto q = std::make_shared<Image>();
  auto p = std::make_shared<Audit>(q.get());
  auto a = p;
  p.reset();
  q.reset();
  a.reset();
}
void unique() {
  auto q = std::make_shared<Image>();
  auto p = std::make_unique<Audit>(q.get());
  q.reset();
}
void page() {
  auto p = std::make_shared<Page>();
  p->data->x = 1;
  p.reset();
}
void free_page() {
  auto p = std::make_shared<Page>();
  auto q = p->data;
  p.reset();
  q->x = 1;
}
struct Lock {
  std::weak_ptr<Lock> w;
  ~Lock() {
    auto current = w.lock();
    if (current) {
      int *bad = nullptr;
      *bad = 1;
    }
  }
};
void during() {
  auto p = std::make_shared<Lock>();
  p->w = p;
  p.reset();
}
struct Nest {
  std::shared_ptr<Page> page;
  ~Nest() { page->data->x = 2; }
};
void nest() {
  auto n = std::make_shared<Nest>();
  n->page = std::make_shared<Page>();
  n.reset();
}
struct Empty {
  ~Empty() {}
};
void lone() { auto e = std::make_shared<Empty>(); }
struct Many {
  std::shared_ptr<Empty> a, b;
};
void many() {
  auto p = std::make_shared<Many>();
  p->a = std::make_shared<Empty>();
  p->b = std::make_shared<Empty>();
}
void repeat(bool again) {
  while (again) {
    auto p = std::make_shared<Page>();
    p->data->x = 2;
  }
}
void plain() {
  auto p = std::make_shared<Image>();
  auto copy = p;
  copy->x = 1;
}
struct Stable {
  std::shared_ptr<Image> target;
  std::shared_ptr<Audit> watcher;
};
struct Reversed {
  std::shared_ptr<Audit> watcher;
  std::shared_ptr<Image> target;
};
void safe_order() {
  auto p = std::make_shared<Stable>();
  p->target = std::make_shared<Image>();
  p->watcher = std::make_shared<Audit>(p->target.get());
}
void unsafe_order() {
  auto p = std::make_shared<Reversed>();
  p->target = std::make_shared<Image>();
  p->watcher = std::make_shared<Audit>(p->target.get());
}
void safe_stack() {
  Stable p;
  p.target = std::make_shared<Image>();
  p.watcher = std::make_shared<Audit>(p.target.get());
}
void unsafe_stack() {
  Reversed p;
  p.target = std::make_shared<Image>();
  p.watcher = std::make_shared<Audit>(p.target.get());
}
struct Owner {
  std::shared_ptr<Image> target;
  std::shared_ptr<Audit> watcher;
  ~Owner() { target->x = 1; }
};
void body() {
  auto p = std::make_shared<Owner>();
  p->target = std::make_shared<Image>();
  p->watcher = std::make_shared<Audit>(p->target.get());
}
"""


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "allocate.cpp"
    path.write_text(SOURCE)
    output = path.with_suffix(".json")
    subprocess.run(
        [ROOT / "lifegraph", "--core", path, "--json", output],
        check=True,
        capture_output=True,
    )
    report = json.loads(output.read_text())

rows = {f["name"]: f for f in report["functions"]}
for status, names in {
    "LIVE": (
        "acquired arr assigned constructed custom during good lone managed manual "
        "manual_empty many nest page plain repeat separate sharedArray together "
        "uniqueArray body safe_order safe_stack"
    ),
    "INVALID": (
        "bad free_page initialized inverse last manual_drop mismatch old_array "
        "sharedRelease unique unsafe_order unsafe_stack"
    ),
    "UNKNOWN": "dependent placement undefined uninitialized",
}.items():
    for name in names.split():
        assert rows[name]["status"] == status, rows[name]

assert rows["repeat"]["merged"] > 0
for name in "mismatch", "inverse":
    assert rows[name]["observations"][-1]["action"] == "mismatched allocation form"
for name in "custom", "page", "nest", "manual":
    releases = [s for s in rows[name]["observations"] if s["action"] == "delete"]
    assert sum("Page::~Page" in s["path"] for s in releases) == 1, releases
for name in "bad", "last", "unique", "unsafe_order", "unsafe_stack":
    last = rows[name]["observations"][-1]
    assert not last["live"] and "Audit::~Audit" in last["path"], last
assert rows["during"]["observations"][-1]["live"]
retained = {s["function"] for s in report["graph"]["snapshots"] if s["possible_storage_retention"]}
assert rows["together"]["id"] in retained
assert rows["separate"]["id"] not in retained
print("Allocation forms, constructors, weak expiration and last-owner cleanup OK")
