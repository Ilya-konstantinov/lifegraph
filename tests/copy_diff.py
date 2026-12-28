"""End-to-end review of local shared handle copies. Operate on disposable sources."""

import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

CLI = Path(__file__).resolve().parents[1] / "lifegraph"
TEXT = """#include <memory>
#include <vector>
using P = std::shared_ptr<int>;
using V = std::vector<P>;
// A UTF-8 label (café) shifts the byte offsets of both edits.
int demo(V& input, V& output) {
    P first = input[0];
    const P second = input[1];
    output.push_back(second);
    return *first;
}"""


def invoke(*args, error=None):
    result = subprocess.run(
        [CLI, "--core", source, *args], cwd=work, capture_output=True, text=True, timeout=60
    )
    assert source.read_bytes() == original
    if error is None:
        assert result.returncode == 0, result.stderr
    else:
        assert result.returncode != 0 and error in result.stderr, result.stderr
        assert "Traceback" not in result.stderr


def reject(*sites, error):
    args = [arg for site in sites for arg in ("--copy-site", site)]
    invoke(*args, "--review-diff", rejected, error=error)
    assert not rejected.exists()


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp).resolve()
    source = work / "lib/demo.cpp"
    source.parent.mkdir()
    original = TEXT.encode()
    source.write_bytes(original)
    patch = work / "review.diff"
    rejected = work / "rejected.diff"
    report = work / "review.json"

    invoke(
        "--copy-site",
        "lib/demo.cpp:7",
        "--copy-site",
        f"{source}:8",
        "--review-diff",
        patch,
        "--json",
        report,
    )
    review = json.loads(report.read_text())["copy_review"]
    assert review["status"] == "REVIEW" and review["lifetime"] == "UNPROVEN"
    assert review["parsed"] and Path(review["base"]) == work
    assert review["sha256"] == {str(source): hashlib.sha256(original).hexdigest()}
    assert len(review["edits"]) == 2
    changes = {row["strategy"]: row for row in review["edits"]}
    assert changes["pointee_borrow"]["new"] == "auto* const first = (input[0]).get();"
    assert changes["handle_reference"]["new"] == "const auto& second = input[1];"
    for row in review["edits"]:
        assert Path(row["file"]) == source
        assert original[row["start"] : row["end"]] == row["old"].encode()

    # Check and apply only to a separate copy. No trailing newline in TEXT.
    with tempfile.TemporaryDirectory() as other:
        clone = Path(other) / "lib/demo.cpp"
        clone.parent.mkdir()
        clone.write_bytes(original)
        subprocess.run(["git", "apply", "--check", patch], cwd=other, check=True)
        assert clone.read_bytes() == original
        subprocess.run(["git", "apply", patch], cwd=other, check=True)
        expected = TEXT.replace("P first = input[0];", changes["pointee_borrow"]["new"])
        expected = expected.replace(
            "const P second = input[1];", changes["handle_reference"]["new"]
        )
        assert clone.read_bytes() == expected.encode()
        assert source.read_bytes() == original

    before = patch.read_bytes()
    invoke("--copy-site", f"{source}:7", "--review-diff", patch, error="new --review-diff")
    assert patch.read_bytes() == before
    invoke("--copy-site", f"{source}:7", error="--review-diff")
    reject(error="--copy-site")
    reject("lib/demo.cpp:7", f"{source}:07", error="Duplicate copy site")
    reject("lib/demo.cpp:0", error="Expected --copy-site")
    reject("lib/demo.cpp:4294967296", error="Expected --copy-site")
    reject("missing.cpp:7", error="missing.cpp")
    reject("lib/demo.cpp:7", "lib/demo.cpp:999", error="No eligible editable copy")

    original = (
        TEXT
        + """
int ambiguous(P p) {
    P a = p; P b = p;
    return *a + *b;
}
int blocked(P p) {
    P x = p;
    p.reset();
    return *x;
}
int type_sensitive(P p) {
    P x = p;
    static_assert(sizeof(decltype(x)) == sizeof(P));
    return *x;
}
"""
    ).encode()
    source.write_bytes(original)
    reject("lib/demo.cpp:13", error="Multiple copies")
    reject("lib/demo.cpp:7", "lib/demo.cpp:17", error="No eligible editable copy")
    reject("lib/demo.cpp:22", error="No eligible editable copy")

    header = source.with_suffix(".hpp")
    header.write_text("inline int from_header(P p) {\n    P x = p;\n    return *x;\n}\n")
    original += b'#include "demo.hpp"\n'
    source.write_bytes(original)
    reject("lib/demo.hpp:2", error="Expected the selected main file")

print("C++ copy review diff checks passed")
