"""Scoped copy obligations need an explicit stability contract, including in Lean."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = """#include <memory>
#include <vector>
using P=std::shared_ptr<int>;
using V=std::vector<P>;
int sample(const V &v, bool take, bool skip){
    auto local = v[0];
    static_assert(sizeof(*local) == sizeof(int));
    if (skip) return 0;
    if (take) return *local;
    return *local + 1;
}
void loop(const V &v, bool again, bool jump, bool leave){
    while (again) {
        auto copy = v[0];
        if (jump) continue;
        if (leave) break;
        int read = *copy;
    }
}
int blocked(P &p) {
    auto x = p;
    p.reset();
    return *x;
}
"""


def run(lines, *opts, expect=0, prove=False):
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        f = base / "demo.cpp"
        f.write_text(PROGRAM)
        patch = base / "test.diff"
        certs = base / "proofs"
        out = base / "result.json"
        args = [ROOT / "lifegraph", "--core", f, "--json", out, *opts]
        if lines:
            args += ["--review-diff", patch]
        for line in lines:
            args += ["--copy-site", f"{f}:{line}"]
        if prove:
            args += ["--cert-dir", certs]
        proc = subprocess.run(args, cwd=base, capture_output=True, text=True)
        assert f.read_text() == PROGRAM
        assert proc.returncode == expect, (proc.stderr, proc.stdout)
        if expect and expect != 3:
            assert not patch.exists()
            return proc.stderr
        data = json.loads(out.read_text())["copy_review"]
        if prove and not expect:
            for model in data["stable_copies"]:
                file = Path(model["proof"]["certificate"])
                assert "theorem stable_copy_event" in file.read_text()
        return data


FLAG = "--assume-stable-copies"
assert "requires --copy-site" in run([], FLAG, expect=2)
assert "stable_copies" not in run([6])
assert "No eligible editable copy" in run([21], FLAG, expect=2)
review = run([6, 14], FLAG, prove=True)
assert review["status"] == "REVIEW" and review["lifetime"] == "UNPROVEN", review
assert len(review["stable_copies"]) == 2
for i, m in enumerate(review["stable_copies"]):
    assert m["status"] == "CHECKED" and m["proof"]["status"] == "PROVED", m
    assert m["mode"] == "stable_copy" and m["holds"] == 1
    assert m["expected_uses"] == m["projected_uses"]
    assert len(m["expected_uses"]) == (2 if i == 0 else 1)
    assert len(m["remove"]) == 4, m
    assert len([r for r in m["remove"] if "@cleanup:" in r]) == 3
    assert all(state[2:] == [1, False] for state in m["states"])

# Selecting another function provides no proof for this site.
no = run([6], FLAG, "--root", "loop", expect=3, prove=True)
assert no["stable_copies"][0]["status"] == "UNKNOWN", no
print("Scoped local copies, loop exits and explicit proof conditions OK")
