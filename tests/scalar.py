"""Scalar expression effects and null tests in genuine Clang CFGs."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
enum class Mode { read, write };
constexpr int offset = 1;
struct Node {
  int x;
  std::shared_ptr<Node> child;
  bool active() const { return x != 0; }
};
int read_node(Node *p) { return p->x; }
int external(Node *);
int scalars() {
  auto p = std::make_shared<Node>();
  (void)p.get();
  auto m = static_cast<Mode>(offset);
  p->x = static_cast<int>(m) + int(Mode::read);
  return static_cast<unsigned>(read_node(p.get())) + sizeof(p->x);
}
int dead_read() {
  auto p = std::make_shared<Node>();
  auto q = p.get();
  p.reset();
  return int(read_node(q));
}
int unevaluated() {
  Node *p = nullptr;
  return sizeof(read_node(p)) + sizeof(p->x) + alignof(Node);
}
int conditional_call() {
  auto p = std::make_shared<Node>();
  if (p->active()) return p->x;
  return 0;
}
int unknown_call() {
  auto p = std::make_shared<Node>();
  return external(p.get());
}
int unordered() {
  auto p = std::make_shared<Node>();
  return read_node(p.get()) + p->x;
}
void raw_tests() {
  Node *p = nullptr;
  if (p != nullptr) p->x = 0;
  if (nullptr != p) p->x = 1;
  if (nullptr == p) return;
  p->x = 2;
}
void raw_invalid() {
  Node *p = nullptr;
  if (p == nullptr) p->x = 1;
}
void shared_tests() {
  auto p = std::make_shared<Node>();
  if (p->child != nullptr) p->child->x = 0;
  if (nullptr != p->child) p->child->x = 1;
  if (!(nullptr == p->child)) p->child->x = 2;
  if (static_cast<bool>(p->child)) p->child->x = 3;
  if (p->child == nullptr) return;
  p->child->x = 4;
}
void shared_invalid() {
  auto p = std::make_shared<Node>();
  Node *q = nullptr;
  if (nullptr != p) q->x = 1;
}
struct Odd {};
bool operator==(const std::shared_ptr<Odd>&, std::nullptr_t);
void custom_equality() {
  auto p = std::make_shared<Odd>();
  if (p == nullptr) p.reset();
}
"""

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "scalar.cpp"
    output = Path(tmp) / "scalar.json"
    source.write_text(SOURCE)
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", output],
        check=True,
        capture_output=True,
    )
    report = json.loads(output.read_text())
    rows = {row["name"]: row for row in report["functions"]}
    for name in ("scalars", "unevaluated", "conditional_call", "raw_tests", "shared_tests"):
        assert rows[name]["status"] == "LIVE", rows[name]
    for name in ("raw_invalid", "shared_invalid", "dead_read"):
        assert rows[name]["status"] == "INVALID", rows[name]
    for name in ("unknown_call", "unordered", "custom_equality"):
        assert rows[name]["status"] == "UNKNOWN", rows[name]
    assert "order-dependent" in rows["unordered"]["reason"], rows["unordered"]
    assert not rows["unevaluated"]["observations"]
    assert rows["dead_read"]["observations"][-1]["live"] is False
    assert any("Node::active" in obs["path"] for obs in rows["conditional_call"]["observations"])

print("Scalar calls, casts, argument order, unevaluated operands and null guards OK")
