"""Reparse the selected diff and verify only the selected typed substitutions."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = """#include <memory>
struct Image { int x; };
int inspect(std::shared_ptr<Image> p);
"""
SOURCE = """#include "api.hpp"
int inspect(std::shared_ptr<Image> p) {
    auto first = p;
    auto last = p;
    return first->x + last->x;
}
"""
CALLER = """#include "api.hpp"
int go() {
    auto p = std::make_shared<Image>();
    return inspect(p);
}
"""


def run(lines, extra="", *options, program=SOURCE):
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        (base / "api.hpp").write_text(HEADER)
        source = base / "source.cpp"
        source.write_text(program)
        caller = base / "caller.cpp"
        caller.write_text(CALLER + extra)
        target = base / "check.json"
        patch = base / "review.diff"
        selected = [s for line in lines for s in ("--copy-site", f"{source}:{line}")]
        subprocess.run(
            [
                ROOT / "lifegraph",
                "--core",
                source,
                "--with-tu",
                caller,
                *options,
                *selected,
                "--review-diff",
                patch,
                "--json",
                target,
            ],
            check=True,
            capture_output=True,
            cwd=base,
        )
        assert source.read_text() == program
        assert caller.read_text() == CALLER + extra
        subprocess.run(["git", "apply", "--check", patch], check=True, cwd=base)
        r = json.loads(target.read_text())
        audit = r["copy_review"]
        assert audit["status"] == "REVIEW" and audit["parsed"]
        return audit, {f["name"]: f["id"] for f in r["functions"]}


for selected in ([3], [4], [3, 4]):
    audit, functions = run(selected)
    assert audit["lifetime"] == "CHECKED", audit
    replay = audit["replay"]
    assert set(replay["entries"]) == {functions[x] for x in ("go", "inspect")}
    assert replay["conditional"] == [functions["inspect"]]
    assert replay["outside_scope"] == []
    assert len(replay["sites"]) == len(selected)
    assert len(audit["edits"]) == len(selected)

# A caller with unknown effects cannot be hidden behind a good standalone
# callee, even if execution stopped before it could reach the edited site.
opaque = """
void other();
int incomplete() {
  auto p=std::make_shared<Image>();
  other();
  return inspect(p);
}
"""
audit, _ = run([3], opaque)
assert audit["lifetime"] == "UNPROVEN", audit
assert "Incomplete caller" in audit["replay"]["reason"]
audit, functions = run([3], opaque, "--root", "go")
assert audit["lifetime"] == "CHECKED", audit
assert audit["replay"]["entries"] == [functions["go"]]
assert audit["replay"]["conditional"] == []
assert len(audit["replay"]["outside_scope"]) == 2
# Dropping one or more destructors inside a nested scope must keep later
# allocation identities aligned with the same original source locations.
scopes = """#include "api.hpp"
int inspect(std::shared_ptr<Image> p) {
    {
        auto x = p;
        auto y = p;
        int seen = x->x + y->x;
    }
    auto q = std::make_shared<Image>();
    auto z = q;
    return z->x;
}
"""
for selected in ([4, 9], [4, 5, 9]):
    audit, functions = run(selected, program=scopes)
    assert audit["lifetime"] == "CHECKED", audit
    assert len(audit["replay"]["sites"]) == len(selected)
    assert set(audit["replay"]["entries"]) == {functions[x] for x in ("go", "inspect")}
print("Rebuilt C++ lifetime replay, selected subset and caller scope OK")
