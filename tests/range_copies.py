"""Exercise the actual range edit and its per-iteration lifetime projection."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = """#include <memory>
#include <vector>
struct Item {
    std::vector<int> items;
    int count() const { return 1; }
    int count() { return 2; }
};
using P = std::shared_ptr<Item>;
using V = std::vector<P>;
int same(const V& owners, bool skip) {
    int value = 0;
    for (auto item : owners) {
        if (skip) continue;
        value += item->items.size();
    }
    return value;
}
int qualified(const V& owners) {
    int value = 0;
    for (std::shared_ptr<const Item> item : owners)
        value += item->items.size();
    return value;
}
int overload(const V& owners) {
    int value = 0;
    for (std::shared_ptr<const Item> item : owners)
        value += item->count();
    return value;
}
void modified(V& owners) {
    for (auto item : owners) {
        int value = item->count();
        owners.clear();
        break;
    }
}
#define LOOP for (auto item : owners)
int macro(const V& owners) {
    int value = 0;
    LOOP value += item->items.size();
    return value;
}
int main() {
    V v{std::make_shared<Item>(), std::make_shared<Item>()};
    v[0]->items = {1, 2};
    v[1]->items = {3};
    return same(v, true) || same(v, false) != 3 || qualified(v) != 3 || overload(v) != 2;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    src = base / "range.cpp"
    src.write_text(PROGRAM)
    out = base / "report.json"
    patch = base / "review.diff"
    opts = [arg for line in (12, 20) for arg in ("--copy-site", f"{src}:{line}")]
    subprocess.run(
        [
            ROOT / "lifegraph",
            "--core",
            src,
            *opts,
            "--review-diff",
            patch,
            "--assume-stable-copies",
            "--json",
            out,
        ],
        check=True,
        capture_output=True,
        cwd=base,
    )
    assert src.read_text() == PROGRAM
    report = json.loads(out.read_text())
    rows = {r["name"]: r for r in report["copy_audit"]["copies"]}
    for name in ("same", "qualified"):
        assert rows[name]["edit"]["kind"] == "range_declaration", rows[name]
    assert "pointee_qualification_change" in rows["overload"]["reasons"], rows["overload"]
    for name in ("overload", "modified", "macro"):
        assert "edit" not in rows[name], rows[name]
    assert "review_pointee_qualification_and_overloads" in rows["qualified"]["assumptions"]
    review = report["copy_review"]
    assert review["lifetime"] == "UNPROVEN" and review["parsed"]
    assert len(review["edits"]) == len(review["stable_copies"]) == 2
    for model in review["stable_copies"]:
        assert model["status"] == "CHECKED", model
        assert model["expected_uses"] == model["projected_uses"]
    for edit in review["edits"]:
        assert edit["strategy"] == "range_reference" and edit["new"] == "const auto& item"
    for variant in ("original", "edited"):
        if variant == "edited":
            subprocess.run(["git", "apply", patch], check=True, cwd=base)
        executable = base / variant
        subprocess.run(["clang++", "-std=c++20", src, "-o", executable], check=True)
        subprocess.run([executable], check=True)
print("Range borrows, const overload boundaries and compiled replay OK")
