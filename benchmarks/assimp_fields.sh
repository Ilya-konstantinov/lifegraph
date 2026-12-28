#!/usr/bin/env bash
# Validate two reciprocal-link scenarios against the unmodified declarations
# and an isolated header overlay. This does not rebuild the importer.
set -euo pipefail
cd "$(dirname "$0")/.."
tree=$(realpath "${1:-build/public/assimp-5.4.3}")
obj=$(realpath "${2:-build/public/project-assimp}")
work=$(mktemp -d "$PWD/build/assimp-fields-XXXXXXXX")
echo "Results in $work"
includes=(-I"$obj/include" -I"$tree/code" -I"$tree/include")
./lifegraph --core benchmarks/assimp_fields.cpp --json "$work/before.json" -- "${includes[@]}"
python3 - "$tree" "$work" <<'PY'
import json
from pathlib import Path
import sys

tree, work = map(Path, sys.argv[1:])
report = json.loads((work / "before.json").read_text())
plan = report["field_plan"]
classes = {"CollectionChild", "GroupObject"}
assert report["borrow_plan"]["borrow"] == plan["weaken"]
assert plan["status"] == "REVIEW" and len(plan["weaken"]) == 2, plan
assert all(any(key.endswith(f"@S@{name}@FI@prev") for key in plan["weaken"]) for name in classes)
rows = {f["name"]: f for f in report["functions"]}
for name, count in (("collectionLinks", 2), ("groupLinks", 2), ("baseLinks", 0)):
    assert rows[name]["status"] == "LIVE"
    assert len(rows[name]["heap_outcomes"][0]["survivors"]) == count

header = Path("AssetLib/Blender/BlenderScene.h")
text = (tree / "code" / header).read_text()
for name, pair in [("CollectionChild", "next, prev"), ("GroupObject", "prev, next")]:
    suffix = " FAIL" if name == "GroupObject" else ""
    old = f"std::shared_ptr<{name}> {pair}{suffix};"
    assert text.count(old) == 1
    fields = [f"std::{'weak' if f == 'prev' else 'shared'}_ptr<{name}> {f}{suffix};" for f in pair.split(", ")]
    text = text.replace(old, "\n    ".join(fields))
(work / header).parent.mkdir(parents=True)
(work / header).write_text(text)
PY
overlay=(-I"$work" -I"$tree/code/AssetLib/Blender")
./lifegraph --core benchmarks/assimp_fields.cpp --json "$work/after.json" -- "${overlay[@]}" "${includes[@]}"
python3 - "$work/after.json" <<'PY'
import json
import sys
from pathlib import Path
report = json.loads(Path(sys.argv[1]).read_text())
rows = {f["name"]: f for f in report["functions"]}
for name in ("collectionLinks", "groupLinks", "baseLinks"):
    assert rows[name]["status"] == "LIVE", rows[name]
    assert rows[name]["heap_outcomes"] and not rows[name]["heap_outcomes"][0]["survivors"]
PY
"${CXX:-clang++}" -std=c++20 "${includes[@]}" benchmarks/assimp_links.cpp -o "$work/original"
"$work/original"
"${CXX:-clang++}" -std=c++20 -DNONOWNING_BACK_LINKS "${overlay[@]}" "${includes[@]}" benchmarks/assimp_links.cpp -o "$work/changed"
"$work/changed"
python3 benchmarks/assimp_raw_overlay.py "$work"
sed 's/second->prev = first;/second->prev = first.get();/; s/b->prev = a;/b->prev = a.get();/' benchmarks/assimp_fields.cpp > "$work/raw.cpp"
./lifegraph --core "$work/raw.cpp" --json "$work/raw.json" -- "${overlay[@]}" "${includes[@]}"
python3 - "$work/raw.json" <<'PY'
import json
import sys
from pathlib import Path
rows = {f["name"]: f for f in json.loads(Path(sys.argv[1]).read_text())["functions"]}
for name in ("collectionLinks", "groupLinks", "baseLinks"):
    assert rows[name]["status"] == "LIVE", rows[name]
    assert rows[name]["heap_outcomes"] and not rows[name]["heap_outcomes"][0]["survivors"]
PY
"${CXX:-clang++}" -std=c++20 -DNONOWNING_BACK_LINKS "${overlay[@]}" "${includes[@]}" benchmarks/assimp_links.cpp -o "$work/raw"
"$work/raw"
