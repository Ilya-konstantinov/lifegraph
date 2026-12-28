"""Borrow copies from a field or local vector only while their owners remain."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = """#include <memory>
#include <vector>
struct Image {int x;};
using P = std::shared_ptr<Image>;
struct Scene {P member;};
int local() {
    Scene scene;
    scene.member = std::make_shared<Image>();
    auto view = scene.member;
    return view->x;
}
int vector_read() {
    std::vector<P> owners;
    owners.push_back(std::make_shared<Image>());
    auto view = owners[0];
    return view->x;
}
int vector_replace() {
    std::vector<P> owners;
    owners.push_back(std::make_shared<Image>());
    auto last = owners.front();
    owners[0] = std::make_shared<Image>();
    return last->x;
}
int drop() {
    std::vector<P> v;
    auto a=std::make_shared<Image>();
    v.push_back(std::move(a));
    auto p=v[0].get();
    v.back().reset();
    return p->x;
}
int wrong_idx() {
    std::vector<P> v;
    v.push_back(std::make_shared<Image>());
    return v[1]->x;
}
int read_elem() {
    std::vector<P> v;
    v.push_back(std::make_shared<Image>());
    auto copy = v.back();
    return copy->x;
}
int read_front() {
    std::vector<P> v;
    v.push_back(std::make_shared<Image>());
    auto copy = v.front();
    return copy->x;
}
int pop() {
    std::vector<P> v;
    v.push_back(std::make_shared<Image>());
    auto last = v[0];
    v.clear();
    return last->x;
}
int field_drop() {
    Scene scene;
    scene.member = std::make_shared<Image>();
    auto last = scene.member;
    scene.member.reset();
    return last->x;
}
int guarded(Scene* s) {
    auto copy = s->member;
    if (copy) return copy->x;
    return 0;
}
int computed(int i) {
    std::vector<P> v;
    v.push_back(std::make_shared<Image>());
    auto copy=v[i];
    return copy->x;
}
"""


with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    src = base / "container.cpp"
    src.write_text(PROGRAM)
    out = base / "report.json"
    diff = base / "review.diff"
    opts = [s for n in (9, 15, 41, 47, 65) for s in ("--copy-site", f"{src}:{n}")]
    subprocess.run(
        [ROOT / "lifegraph", "--core", src, "--json", out, *opts, "--review-diff", diff],
        check=True,
        capture_output=True,
        cwd=base,
    )
    report = json.loads(out.read_text())
    rows = {r["name"]: r for r in report["functions"]}
    plan = report["plan"]
    assert plan["status"] == "CHECKED", plan

    def labels(key):
        return {plan["labels"][s].split(" at ")[0] for s in plan[key]}

    assert labels("kept") == {"field_drop::last", "pop::last", "vector_replace::last"}
    assert labels("borrowed") == {
        "local::view",
        "vector_read::view",
        "read_elem::copy",
        "read_front::copy",
        "guarded::copy",
    }
    assert rows["drop"]["status"] == rows["wrong_idx"]["status"] == "INVALID"
    assert rows["computed"]["status"] == "UNKNOWN"
    assert rows["guarded"]["status"] == "CONDITIONAL" and rows["guarded"]["paths"] == 2

    review = report["copy_review"]
    assert review["lifetime"] == "CHECKED", review
    assert review["replay"]["sites"] == plan["borrowed"]
    assert review["replay"]["conditional"] == [rows["guarded"]["id"]]
    assert src.read_text() == PROGRAM
    subprocess.run(["git", "apply", "--check", diff], check=True, cwd=base)
    subprocess.run(["git", "apply", diff], check=True, cwd=base)
    subprocess.run(
        ["clang++", "-std=c++20", "-fsyntax-only", "-Wno-unused-command-line-argument", src],
        check=True,
    )

print("Field and vector borrows, retained owners and full edited CFG replay OK")
