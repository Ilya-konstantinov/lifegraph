"""Exercise heap effects through the typed-core CLI and real cross-TU calls."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HEADER = r"""
#include <memory>
struct Node {
  int value;
  Node *view;
  std::shared_ptr<Node> next;
  std::weak_ptr<Node> prev;
};
void attach(std::shared_ptr<Node> parent, std::shared_ptr<Node> child);
"""

LIBRARY = r"""
#include "node.hpp"
void attach(std::shared_ptr<Node> parent, std::shared_ptr<Node> child) {
  parent->next = child;
  parent->view = child.get();
  child->prev = parent;
}
"""

CLIENT = r"""
#include "node.hpp"
void linked() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  attach(a, b);
  b.reset();
  auto view = a->view;
  view->value = 1;
  auto child = a->next;
  auto locked = child->prev.lock();
  a.reset();
  locked->value = 2;
}
void detached() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  attach(a, b);
  b.reset();
  a->next.reset();
  auto view = a->view;
  view->value = 1;
}
void expired() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  attach(a, b);
  a.reset();
  auto locked = b->prev.lock();
  locked->value = 1;
}
void guarded(bool drop) {
  auto a = std::make_shared<Node>();
  std::weak_ptr<Node> w = a;
  if (drop) a.reset();
  auto locked = w.lock();
  if (locked) locked->value = 1;
}
void cascade() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  auto c = std::make_shared<Node>();
  auto view = c.get();
  a->next = b;
  b->next = c;
  b.reset();
  c.reset();
  a.reset();
  view->value = 1;
}
void empty_field() {
  auto a = std::make_shared<Node>();
  auto view = a->view;
  view->value = 1;
}
void aliased_owner() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  auto view = a.get();
  auto target = b.get();
  std::shared_ptr<Node> q(a, target);
  a.reset();
  view->value = 1;
  q->value = 2;
}
void aliased_target() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  auto target = b.get();
  std::shared_ptr<Node> q(a, target);
  b.reset();
  q->value = 1;
}
void alternatives(bool left, bool right) {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  auto view = b.get();
  if (left) a->next = b;
  if (right) b.reset();
  view->value = 1;
}
void ring(bool close) {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  attach(a, b);
  if (close) b->next = a;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    client = directory / "client.cpp"
    library = directory / "library.cpp"
    (directory / "node.hpp").write_text(HEADER)
    client.write_text(CLIENT)
    library.write_text(LIBRARY)
    output = directory / "report.json"
    subprocess.run(
        [ROOT / "lifegraph", "--core", client, "--with-tu", library, "--json", output],
        check=True,
    )
    report = json.loads(output.read_text())

assert report["units"] == 2 and not report["skipped"]
rows = {row["name"]: row for row in report["functions"]}
for status, names in {
    "UNKNOWN": ["attach"],
    "LIVE": ["linked", "guarded", "aliased_owner", "ring"],
    "INVALID": ["detached", "expired", "cascade", "empty_field", "aliased_target"],
    "MAYBE": ["alternatives"],
}.items():
    for name in names:
        assert rows[name]["status"] == status, rows[name]

# Only dropping the last local owner without first storing it can invalidate the view.
branch = rows["alternatives"]
assert sum(x["action"] == "access" for x in branch["observations"]) == 4, branch
assert sum(not x["live"] for x in branch["observations"]) == 1, branch

# A weak back edge cannot close the cycle. A strong back edge retains both nodes.
outcomes = rows["ring"]["heap_outcomes"]
assert sorted(len(o["survivors"]) for o in outcomes) == [0, 2], outcomes
for outcome in outcomes:
    if outcome["survivors"]:
        assert outcome["proposal"]["status"] == "REVIEW", outcome
    else:
        assert not outcome["proposal"], outcome

print("Heap fields, weak locks, aliasing owners, cross-TU effects and cycle review OK")
