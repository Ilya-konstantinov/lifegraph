#!/usr/bin/env bash
# Build three Blender importer variants. Instrument the conversion sites so that
# comparing equal outputs cannot be mistaken for exercising either code path.
set -euo pipefail
cd "$(dirname "$0")/.."
tree=$(realpath "${1:-build/public/assimp-5.4.3}")
work=$(mktemp -d "$PWD/build/assimp-import-XXXXXXXX")
echo "Results in $work"
cp -R "$tree" "$work/src"
cp benchmarks/assimp_blender_probe.cpp "$work/probe.cpp"
cp benchmarks/assimp_raw_overlay.py "$work/raw.py"
cd "$work"
python3 - <<'PY'
from pathlib import Path
src = Path("src/code/AssetLib/Blender/BlenderScene.cpp")
text = src.read_text()
read = 'ReadFieldPtr<ErrorPolicy_Fail>(dest.prev, "*prev", db);'
assert text.count(read) == 2
for name in ["CollectionChild", "GroupObject"]:
    start = text.index("Convert<" + name + ">")
    pos = text.index(read, start)
    text = text[:pos] + 'std::fprintf(stdout, "converted ' + name + '\\n");\n    ' + text[pos:]
src.write_text("#include <cstdio>\n" + text)
PY
cmake -S src -B obj -DCMAKE_CXX_COMPILER=clang++ -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF \
  -DASSIMP_BUILD_BLEND_IMPORTER=ON -DASSIMP_NO_EXPORT=ON -DASSIMP_BUILD_TESTS=OFF \
  -DASSIMP_BUILD_ZLIB=ON -DASSIMP_WARNINGS_AS_ERRORS=OFF -DCMAKE_CXX_FLAGS=-Wno-unused-command-line-argument
cmake --build obj --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-8}"
clang++ -std=c++17 probe.cpp -Isrc/include -Iobj/include -Lobj/bin -Lobj/lib -lassimp \
  -Wl,-rpath,"$PWD/obj/bin:$PWD/obj/lib" -o probe
./probe src/test/models/BLEND/*.blend >baseline.log 2>baseline.bin
python3 - <<'PY'
from pathlib import Path
directory = Path("src/code/AssetLib/Blender")
header = directory / "BlenderScene.h"
source = directory / "BlenderScene.cpp"
text, code = header.read_text(), source.read_text()
read = 'ReadFieldPtr<ErrorPolicy_Fail>(dest.prev, "*prev", db);'
for name, pair, suffix in [("CollectionChild", "next, prev", ""), ("GroupObject", "prev, next", " FAIL")]:
    old = f"std::shared_ptr<{name}> {pair}{suffix};"
    assert text.count(old) == 1
    fields = [f"std::{'weak' if f == 'prev' else 'shared'}_ptr<{name}> {f}{suffix};" for f in pair.split(", ")]
    text = text.replace(old, "\n    ".join(fields))
    code = code.replace(read, f'std::shared_ptr<{name}> previous;\n    ReadFieldPtr<ErrorPolicy_Fail>(previous, "*prev", db);\n    dest.prev = previous;', 1)
header.write_text(text)
source.write_text(code)
PY
cmake --build obj --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-8}"
./probe src/test/models/BLEND/*.blend >changed.log 2>changed.bin
cmp baseline.log changed.log
cmp baseline.bin changed.bin
wc -lc baseline.log baseline.bin
python3 - <<'PY'
from pathlib import Path
rows = Path("baseline.log").read_text().splitlines()
for name in ("CollectionChild", "GroupObject"):
    print(name, "conversions", rows.count("converted " + name))
print("imports", sum(" OK " in row for row in rows))
print("errors", [row for row in rows if " ERR " in row])
PY
python3 raw.py src/code
cmake --build obj --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-8}"
./probe src/test/models/BLEND/*.blend >raw.log 2>raw.bin
cmp baseline.log raw.log
cmp baseline.bin raw.bin
echo "Identical importer summaries and mesh bytes for original, weak and raw variants"
