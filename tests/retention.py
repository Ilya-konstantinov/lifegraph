"""Check the graph projection separately from the CFG proof result."""
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def analyze(source):
    with tempfile.TemporaryDirectory() as tmp:
        output = Path(tmp) / "report.json"
        subprocess.run(
            [ROOT / "lifegraph", "--core", source, "--json", output],
            check=True,
            capture_output=True,
        )
        result = json.loads(output.read_text())
        assert not result["plan"]["borrowed"]
        names = {row["id"]: row["name"] for row in result["functions"]}
        graph = result["graph"]
        return graph, {names[s["function"]]: s for s in graph["snapshots"]}


graph, states = analyze(ROOT / "examples/retention.cpp")
assert len(graph["ownership_cycles"]) == 1
assert len(graph["repeated_shared_links"]) == 1
assert any(e["container"] and e["kind"] == "unique" for e in graph["fields"])
ring = states["ring"]
assert ring["survivors"] == ["a", "b"] and not ring["retained"]
assert ring["proposal"]["action"] == "weaken"
assert ring["proposal"]["weaken_fields"] == [
    e["location"] for e in ring["edges"] if e["label"] == "parent"
]
assert states["orphan"]["proposal"]["central_owners"] == ["a", "b"]
assert states["orphan"]["retained"] == ["a", "b"]
cleanup = states["orphan"]["reclamation"]
assert cleanup["strategy"] == "deferred_group", cleanup
assert cleanup["verified"] and set(cleanup["reclaimed"]) == {"a", "b"}, cleanup
assert states["detached"]["retained"] == ["saved"]
assert not states["detached"]["survivors"]
assert not states["cache"]["alive"]
assert states["cache"]["possible_storage_retention"] == ["buffer"]

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "negative.cpp"
    source.write_text(r"""
#include <memory>
#include <vector>
struct N { std::shared_ptr<N> next; std::weak_ptr<N> prev; };
struct Tree { std::unique_ptr<Tree> left; Tree* up; };
void observe(N*);
void weak() {
  auto a=std::make_shared<N>();
  auto b=std::make_shared<N>();
  a->next=b;
  b->prev=a;
  b.reset();
}
void cleared() {
  auto a=std::make_shared<N>();
  std::weak_ptr<N> w=a;
  std::vector<std::shared_ptr<N>> pool;
  pool.push_back(a);
  a.reset();
  pool.clear();
  w.reset();
}
void opaque() { auto a=std::make_shared<N>(); observe(a.get()); }
void alias() { auto a=std::make_shared<N>(); std::shared_ptr<N> b(a,a.get()); }
void separate() { auto a=std::make_shared<N>(); std::shared_ptr<N> b(a.get()); }
void callback() { auto a=std::make_shared<N>(); auto f=[a]{}; }
""")
    graph, states = analyze(source)
    assert not graph["repeated_shared_links"]
    assert set(states) == {"weak", "cleared", "alias"}, states
    assert states["alias"]["owners"] == ["a", "a"]
    assert not states["weak"]["survivors"] and not states["weak"]["proposal"]
    assert not states["cleared"]["alive"] and not states["cleared"]["expired_weak"]
print("Ownership cycles, pool retention, weak storage and unsupported effects passed")
