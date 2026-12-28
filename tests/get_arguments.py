"""A direct call can shed .get() only if its linked lifetime replay succeeds."""

import json
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    for name in ("model.hpp", "client.cpp", "library.cpp"):
        shutil.copyfile(ROOT / "examples/core" / name, work / name)
    source = work / "client.cpp"
    original = source.read_text()
    cli = [ROOT / "lifegraph", "--core", source]

    def run(stem, line, linked=True):
        patch = work / f"{stem}.diff"
        report = work / f"{stem}.json"
        cmd = cli + (["--with-tu", "library.cpp"] if linked else [])
        cmd.extend(["--copy-site", f"client.cpp:{line}", "--review-diff", patch, "--json", report])
        before = source.read_bytes()
        proc = subprocess.run(cmd, check=False, capture_output=True, text=True, cwd=work)
        assert before == source.read_bytes()
        return proc, patch, report

    unknown, patch, _ = run("incomplete", 5, False)
    assert unknown.returncode == 2 and "linked lifetime replay" in unknown.stderr, unknown
    assert not patch.exists()
    pinned, patch, _ = run("pinned", 11)
    assert pinned.returncode == 2 and not patch.exists()
    success, patch, report = run("linked", 5)
    assert not success.returncode, success.stderr
    data = json.loads(report.read_text())
    rows = {r["name"]: r for r in data["copy_audit"]["copies"]}
    assert "replay_edit" in rows["preview"] and "edit" not in rows["preview"]
    assert "replay_edit" not in rows["keep"]
    review = data["copy_review"]
    assert review["lifetime"] == "CHECKED" and len(review["edits"]) == 1
    assert len(review["argument_edits"]) == 1
    assert review["argument_edits"][0]["old"] == "view.get()"
    assert review["argument_edits"][0]["new"] == "view"
    subprocess.run(["git", "apply", "--check", patch], check=True, cwd=work)
    subprocess.run(["git", "apply", patch], check=True, cwd=work)
    expected = original.replace("auto view = owner;", "auto* const view = (owner).get();")
    assert source.read_text() == expected.replace("draw(view.get());", "draw(view);")
    (work / "main.cpp").write_text("void preview(); void keep(); int main(){preview(); keep();}")
    subprocess.run(
        ["clang++", "-std=c++20", "client.cpp", "library.cpp", "main.cpp", "-o", "demo"],
        check=True,
        cwd=work,
    )
    subprocess.run([work / "demo"], check=True, cwd=work)

    # Every use needs its own argument edit, including identical source text.
    source.write_text(
        original.replace("draw(view.get());", "draw(view.get());\n  draw(view.get());")
    )
    twice, patch, report = run("multiple", 5)
    assert not twice.returncode and patch.read_text().count("+  draw(view);") == 2, twice
    assert len(json.loads(report.read_text())["copy_review"]["argument_edits"]) == 2

    # A pointer retained by opaque code and an escaped return stay blocked.
    source.write_text(
        original.replace("draw(view.get());", "stash(view.get());").replace(
            "void preview()", "void stash(Image*);\nvoid preview()"
        )
    )
    incomplete, patch, _ = run("stash", 6)
    assert incomplete.returncode == 2 and not patch.exists()
    source.write_text(
        original.replace("void preview()", "Image* preview()").replace(
            "draw(view.get());", "draw(view.get());\n  return view.get();"
        )
    )
    escape, patch, _ = run("escape", 5)
    assert escape.returncode == 2 and not patch.exists()
    source.write_text(
        "#define DRAW(x) draw(x.get())\n" + original.replace("draw(view.get());", "DRAW(view);")
    )
    macro, patch, _ = run("macro", 6)
    assert macro.returncode == 2 and not patch.exists()

print("Cross-TU .get() removal, compiled diff and required replay OK")
