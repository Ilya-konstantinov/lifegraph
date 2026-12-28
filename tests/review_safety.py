"""Reject type-sensitive copies even when the edited C++ would still parse."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = """#include <memory>
int chosen() {
    auto p = std::make_shared<int>(1);
    auto q = std::make_shared<int>(2);
    auto x = p;
    auto y = q;
    bool left = sizeof(x) + sizeof(y) > 2 * sizeof(int*);
    if (left) { auto z = std::make_shared<int>(); return *x; }
    return *x + *y;
}
int typed() {
    auto p = std::make_shared<int>(1);
    auto x = p;
    using Handle = decltype(x);
    return sizeof(Handle) + *x;
}
int aligned() {
    auto p = std::make_shared<int>(1);
    auto x = p;
    return alignof(decltype(x)) + *x;
}
int possible(bool left) {
    auto p = std::make_shared<int>();
    auto q = std::make_shared<int>();
    auto x = p;
    auto y = q;
    if (left) return *x;
    return *y;
}
int field() {
    auto p = std::make_shared<int>();
    auto x = p;
    return sizeof(*x) + *x;
}
int compare(std::shared_ptr<int> p) {
    auto x = p;
    return x == p;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    src = base / "types.cpp"
    src.write_text(PROGRAM)
    out = base / "types.json"
    cli = [ROOT / "lifegraph", "--core", src]
    subprocess.run([*cli, "--json", out], check=True, capture_output=True)
    data = json.loads(out.read_text())
    rows = data["copy_audit"]["copies"]
    sensitive = [r for r in rows if r["name"] in ("chosen", "typed", "aligned")]
    assert len(sensitive) == 4
    for row in sensitive:
        assert row["status"] == "BLOCKED" and "handle_type_observed" in row["reasons"], row
        assert "edit" not in row
    plan = data["plan"]
    assert plan["status"] == "CHECKED", plan
    for site in plan["borrowed"]:
        assert plan["labels"][site].startswith(("possible::", "field::")), plan
    assert len(plan["borrowed"]) == 3, plan

    def request(name, *lines):
        opts = [arg for line in lines for arg in ("--copy-site", f"{src}:{line}")]
        diff = base / f"{name}.diff"
        report = base / f"{name}.json"
        proc = subprocess.run(
            [*cli, *opts, "--review-diff", diff, "--json", report],
            capture_output=True,
            text=True,
            cwd=base,
        )
        assert src.read_text() == PROGRAM
        return proc, diff, report

    failed, diff, _ = request("both", 5, 6)
    assert failed.returncode == 2 and "No eligible editable copy" in failed.stderr, failed
    assert not diff.exists()
    # Comparing a raw pointer with a shared handle no longer resolves.
    failed, diff, _ = request("operator", 36)
    assert failed.returncode == 2 and "Edited C++ did not parse" in failed.stderr, failed
    assert not diff.exists()
    # Two distinct return paths and two deleted destructors perturb the
    # order of first use in Clang's CFG. Declaration identity must survive.
    success, diff, report = request("scopes", 25, 26, 32)
    assert not success.returncode, success.stderr
    review = json.loads(report.read_text())["copy_review"]
    assert review["lifetime"] == "CHECKED", review
    assert len(review["replay"]["sites"]) == 3
    subprocess.run(["git", "apply", "--check", diff], check=True, cwd=base)

print("Type observations, changed overloads and stable declaration IDs OK")
