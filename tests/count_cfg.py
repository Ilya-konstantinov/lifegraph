"""Check explicit version 1 operations, receiver identity and lexical protection."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = """
struct Item { void hold(); void drop(); void read(); void other(); };
struct Unrelated { void hold(); void drop(); };
void opaque(Item *);
void callback(Item *p) { p->drop(); }
void unrelated(Unrelated *p) { p->hold(); p->drop(); }
void branch(Item *p, bool b) {
  Item *alias = p;
  alias->hold();
  if (b) { p->drop(); return; }
  p->read();
  alias->drop();
}
void final_owner(Item *p) { p->hold(); p->read(); p->drop(); }
void invalid(Item *p) { p->drop(); }
void ambiguous(Item *p, Item *q) { p->hold(); q->drop(); }
void escaped(Item *p) { p->hold(); opaque(p); p->drop(); }
void changed(Item *p) { p->hold(); p = nullptr; p->drop(); }
void unlisted(Item *p) { p->hold(); p->other(); p->drop(); }
int external();
void suspend(int *);
void resume(int *);
void schedule(Item *);
struct Guard { Guard(int *); ~Guard(); };
struct Key { Key(int); ~Key(); };
struct Store { Item *current(); int offset(Item *, const Key &); };
struct Db {
  int mu, wrong;
  Store *store, *other;
  void sizes(int n, int *out) {
    Guard lock(&mu);
    Item *p = store->current();
    p->hold();
    for (int i = 0; i < n; ++i) {
      Key lo(i);
      Key hi(i + 1);
      int a = store->offset(p, lo);
      int b = store->offset(p, hi);
      out[i] = b >= a ? b - a : 0;
    }
    p->drop();
  }
  void scalar_prefix(int n) {
    int empty;
    int a = n + 2, b(a);
    ;
    Guard lock(&mu);
    unsigned total{0};
    const bool ready = b > 0;
    int unsized;
    Item *p = store->current();
    p->hold();
    if (ready) p->read();
    p->drop();
  }
  void hidden_call() {
    int a = external();
    Guard lock(&mu); Item *p = store->current(); p->hold(); p->drop();
  }
  void hidden_mutation(int n) {
    Guard lock(&mu);
    int a = ++n;
    Item *p = store->current(); p->hold(); p->drop();
  }
  void field_read() {
    int a = wrong;
    Guard lock(&mu); Item *p = store->current(); p->hold(); p->drop();
  }
  void volatile_value() {
    Guard lock(&mu); volatile int a = 0;
    Item *p = store->current(); p->hold(); p->drop();
  }
  void unready_value() {
    int empty;
    Guard lock(&mu); int n = empty;
    Item *p = store->current(); p->hold(); p->drop();
  }
  void jump() {
    goto start;
    int empty;
    start: Guard lock(&mu);
    Item *p = store->current(); p->hold(); p->drop();
  }
  void temporary_unlock() {
    int empty; Guard lock(&mu); int i = 0;
    Item *p = store->current(); p->hold(); suspend(&mu); resume(&mu); p->drop();
  }
  int concurrent() {
    Guard lock(&mu); Item *p = store->current();
    p->hold(); schedule(p); p->drop(); return 0;
  }
  void wrong_mutex() {
    Guard lock(&wrong); Item *p = store->current(); p->hold(); p->drop();
  }
  void wrong_getter() {
    Guard lock(&mu); Item *p = other->current(); p->hold(); p->drop();
  }
  void expired() {
    { Guard lock(&mu); }
    Item *p = store->current(); p->hold(); p->drop();
  }
  void reset() {
    Guard lock(&mu); Item *p = store->current(); p->hold(); store = other; p->drop();
  }
  void early_unlock() {
    Guard lock(&mu); Item *p = store->current(); p->hold(); lock.~Guard(); p->drop();
  }
  void wrong_receiver() {
    Guard lock(&mu); Item *p = store->current(); p->hold(); other->current()->drop();
  }
  void leaking() {
    Guard lock(&mu); Item *p = store->current(); p->hold(); opaque(p); p->drop();
  }
};
"""
PRESERVES = ["Store::offset", "Key::Key", "Key::~Key"]
ISOLATED = ["branch", "final_owner", "invalid", "ambiguous", "escaped", "changed", "unlisted"]


def profile(preserves):
    return {
        "version": 1,
        "resources": {
            "Item": {
                "acquire": "hold",
                "release": "drop",
                "use": ["read"],
                "initial": 0,
                "destruction": "last_release",
            }
        },
        "entries": {
            name: {
                "resource": "Item",
                "holds": int(name != "final_owner"),
                "effects": "isolated_count_only",
            }
            for name in ISOLATED
        },
        "unlock": ["suspend"],
        "callbacks": ["schedule"],
        "protected": [
            {
                "mutex": "Db::mu",
                "guard": "Guard::Guard",
                "container": "Db::store",
                "getter": "Store::current",
                "resource": "Item",
                "preserves": preserves,
                "effects": "exclusive_guard_stable_owner_count_only",
            }
        ],
    }


def run(tmp, name, preserves, **extra):
    source = tmp / "main.cpp"
    source.write_text(SOURCE)
    contracts = tmp / "contracts.json"
    contracts.write_text(json.dumps(profile(preserves) | extra))
    output = tmp / (name + ".json")
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--contracts", contracts, "--json", output],
        check=True,
        capture_output=True,
    )
    counts = json.loads(output.read_text())["counts"]
    sites = counts["sites"]
    assert all(s["resource"] == "Item" for s in sites)
    assert all(s["location"].startswith(str(source) + ":") for s in sites)
    assert all(s["callee"] in ("Item::hold", "Item::drop") for s in sites)
    assert [s["kind"] for s in sites if s["name"] == "callback"] == ["release"]
    assert not any(s["name"] == "unrelated" for s in sites)
    return {m["name"]: m for m in counts["models"]}


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        directory = Path(work)
        rows = run(directory, "full", PRESERVES)
        assert len(rows) == len(ISOLATED) + 17
        assert rows["branch"]["mode"] == "isolated"
        assert rows["Db::sizes"]["mode"] == "protected"
        for function, size in [("branch", 3), ("Db::sizes", 2), ("Db::scalar_prefix", 2)]:
            row = rows[function]
            assert row["status"] == "CHECKED" and len(row["remove"]) == size, row
        assert rows["final_owner"]["status"] == "KEEP"
        assert rows["invalid"]["status"] == "INVALID"
        for name, row in rows.items():
            if name not in ("branch", "Db::sizes", "Db::scalar_prefix", "final_owner", "invalid"):
                assert row["status"] == "UNKNOWN" and row["reason"] and not row["remove"], row
        assert "unlock site suspend at " in rows["Db::temporary_unlock"]["reason"]
        assert "callback registration site schedule at " in rows["Db::concurrent"]["reason"]
        assert "main.cpp:" in rows["Db::concurrent"]["reason"]
        for index, missing in enumerate(PRESERVES):
            weaker = run(directory, f"weak{index}", [x for x in PRESERVES if x != missing])
            blocked = weaker["Db::sizes"]
            assert blocked["status"] == "UNKNOWN" and missing in blocked["reason"], blocked
            assert not blocked["remove"]
        conflict = run(directory, "conflict", PRESERVES, unlock=["Item::hold"])
        assert conflict["branch"]["status"] == "UNKNOWN"
        assert not conflict["Db::sizes"]["remove"]
