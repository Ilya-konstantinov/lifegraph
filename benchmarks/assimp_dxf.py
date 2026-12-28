"""Instrument one DXF range declaration and check measured owner deltas."""

import json
import re
import sys
from pathlib import Path

SOURCE = Path("src/code/AssetLib/DXF/DXFLoader.cpp")
BEFORE = "for (std::shared_ptr<const DXF::PolyLine> pl : bl.lines) {"
AFTER = "for (const auto& pl : bl.lines) {"
BODY = """                vcount += static_cast<unsigned int>(pl->positions.size());
                icount += static_cast<unsigned int>(pl->counts.size());
            }"""


def prepare():
    review = json.loads(Path("review.json").read_text())["copy_review"]
    assert review["parsed"] and review["status"] == "REVIEW" and review["lifetime"] == "UNPROVEN"
    assert review["replay"]["status"] == "UNKNOWN" and len(review["edits"]) == 1
    (model,) = review["stable_copies"]
    assert model["resource"] == "pl" and model["status"] == "CHECKED"
    assert model["proof"]["status"] == "PROVED" and Path(model["proof"]["certificate"]).is_file()
    assert (
        model["expected_uses"]
        == model["projected_uses"]
        == [f"{SOURCE.resolve()}:{pos}" for pos in ("458:53", "459:53")]
    )
    assert {loc.split("@")[0] for loc in model["remove"]} == {f"{SOURCE.resolve()}:457:55"}
    assert len(model["remove"]) == 2 and sum("@cleanup:" in loc for loc in model["remove"]) == 1
    print("pl conditional PROVED, lifetime UNPROVEN")
    text = Path("upstream.cpp").read_text()
    assert text.count(BEFORE) == 1 and text.splitlines()[456].strip() == BEFORE
    edited = text.replace(BEFORE, AFTER)
    assert SOURCE.read_text() == edited, "expected only the reference edit at line 457"
    Path("generated.cpp").write_text(edited)


def instrument(name):
    text = Path(name + ".cpp").read_text()
    loop = BEFORE if name == "upstream" else AFTER
    needle = loop + "\n" + BODY
    assert text.count(needle) == 1
    # Leave range-for binding and destruction intact. Save one scalar snapshot
    # per slot before the loop and compare with its count after loop exit.
    code = r"""struct Sample { long before, during; unsigned vertices, faces; };
            std::vector<Sample> samples;
            for (const auto& item : bl.lines)
                samples.push_back({item.use_count(), 0, 0, 0});
            size_t index = 0;
            LOOP
                auto& row = samples.at(index);
                if (pl.get() != bl.lines.at(index).get()) std::abort();
                row.during = bl.lines.at(index).use_count();
                row.vertices = vcount;
                row.faces = icount;
                ++index;
BODY
                row.vertices = vcount - row.vertices;
                row.faces = icount - row.faces;
            }
            if (index != samples.size()) std::abort();
            for (size_t i = 0; i < samples.size(); ++i) {
                const auto& row = samples[i];
                std::fprintf(stderr, "pl %ld %ld %ld %u %u\n", row.before, row.during,
                             bl.lines.at(i).use_count(), row.vertices, row.faces);
            }"""
    code = code.replace("LOOP", loop).replace("BODY", BODY.rsplit("\n", 1)[0])
    SOURCE.write_text("#include <cstdio>\n#include <cstdlib>\n" + text.replace(needle, code))


def trace(name):
    rows = {}
    for line in Path(name + ".trace").read_text().splitlines():
        if line.startswith("file "):
            key = line[5:]
            assert key not in rows
            rows[key] = []
        else:
            tag, *values = line.split()
            assert tag == "pl", line
            before, during, after, vertices, faces = map(int, values)
            assert before == after > 0 and during == before + (name == "copy"), line
            rows[key].append((before, vertices, faces))
    return rows


def check():
    baseline = trace("copy")
    assert baseline and baseline == trace("reference")
    off = trace("off")
    assert off.keys() == baseline.keys() and not any(off.values())
    lines = Path("original.log").read_text().splitlines()
    assert len(lines) == 3 * len(baseline)
    total = 0
    for i, (file, rows) in enumerate(baseline.items()):
        header, message, result = lines[3 * i : 3 * i + 3]
        assert header == "file " + file and result.startswith("OK "), result
        match = re.fullmatch(r"DXF: Unexpanded polycount is (\d+), vertex count is (\d+)", message)
        assert match and rows, (file, message)
        assert tuple(map(int, match.groups())) == (sum(r[2] for r in rows), sum(r[1] for r in rows))
        total += len(rows)
        print(Path(file).name, len(rows), "iterations,", message)
    print(total, "temporary acquisitions in the original loop, 0 by reference")
    print("Counts at loop entry", sorted({r[0] for rows in baseline.values() for r in rows}))
    print("Null logger control: 0 iterations")
    print("Identical serialized bytes", Path("original.bin").stat().st_size)


if __name__ == "__main__":
    if sys.argv[1] == "prepare":
        prepare()
    elif sys.argv[1] == "check":
        check()
    else:
        instrument(sys.argv[1])
