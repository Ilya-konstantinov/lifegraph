"""Measure reference counts from existing slots, without creating an owner."""

import json
import sys
from pathlib import Path


def instrument(variant):
    dest = Path("src/code/AssetLib/Blender/BlenderLoader.cpp")
    text = Path("upstream.cpp").read_text()
    assert "long before =" not in text
    edits = json.loads(Path("analysis.json").read_text())["copy_review"]["edits"]
    assert len(edits) == 2
    for label, slot, original, observer, boundary in [
        (
            "mat",
            "mesh->mat[it.first]",
            "std::shared_ptr<Material> mat",
            "const auto& mat" if variant == "both" else None,
            "        } else\n            out->mMaterialIndex = static_cast<unsigned int>(-1);",
        ),
        (
            "pMat",
            "mesh->mat[m]",
            "const std::shared_ptr<Material> pMat",
            "auto* const pMat" if variant != "original" else None,
            "    }\n\n    // collect texture coordinates, they",
        ),
    ]:
        declaration = f"{original} = {slot};"
        assert text.count(declaration) == text.count(boundary) == 1
        rhs = f"({slot}).get()" if observer and label == "pMat" else slot
        if observer:
            assert any(
                row["old"] == declaration and row["new"] == f"{observer} = {rhs};" for row in edits
            ), (declaration, edits)
        start = text.index(declaration)
        stop = text.index(boundary, start)
        text = (
            text[:start]
            + f"""
            long before = {slot}.use_count();
            long during;
            int extra = 0;
            {{
                {observer or original} = {rhs};
                during = {slot}.use_count();
                std::fprintf(stderr, "enter {label}\\n");
"""
            + text[start + len(declaration) : stop]
            + f"""
            }}
            std::fprintf(stderr, "{label} %ld %ld %ld %d\\n",
                         before, during, {slot}.use_count(), extra);
"""
            + text[stop:]
        )
    for site in ("conv_data.materials_raw.push_back(mat);", "if (pLoop) {"):
        assert text.count(site) == 1
        text = text.replace(site, site + " ++extra;")
    dest.write_text("#include <cstdio>\n" + text)
    Path(f"{variant}.instrumented.cpp").write_text(dest.read_text())


def check():
    expected = []
    for variant in ("original", "observer", "both"):
        events = []
        active = None
        for line in Path(f"{variant}.trace").read_text().splitlines():
            if line.startswith("enter "):
                assert active is None
                active = line.split()[1]
                continue
            if line.startswith("file "):
                assert active is None
                file = line.split()[1]
                continue
            site, *fields = line.split()
            assert site == active and site in ("mat", "pMat"), line
            active = None
            before, during, after, extra = map(int, fields)
            owned = variant == "original" or (variant == "observer" and site == "mat")
            assert before > 0 and during == before + owned, line
            assert after == before + (extra if site == "mat" else 0), line
            events.append((file, site, before, after, extra))
        assert active is None
        if variant == "original":
            expected = events
        assert events == expected, variant
    for name in ("mat", "pMat"):
        subset = [e for e in expected if e[1] == name]
        assert subset, name
        print(
            name,
            "visits",
            len(subset),
            "models",
            len({e[0] for e in subset}),
            "insertions" if name == "mat" else "UV hits",
            sum(e[4] for e in subset),
            "initial counts",
            sorted({e[2] for e in subset}),
        )
    rows = Path("original.log").read_text().splitlines()
    print("imports", sum(" OK " in row for row in rows), "of", len(rows))
    print("errors", [row for row in rows if " ERR " in row])
    print("identical output bytes", Path("original.bin").stat().st_size)


if __name__ == "__main__":
    if sys.argv[1] == "check":
        check()
    else:
        instrument(sys.argv[1])
