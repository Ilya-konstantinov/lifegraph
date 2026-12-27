#!/usr/bin/env bash
# Compare three final-use moves in a private copy of Assimp 5.4.3.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source_tree=$(realpath "${1:?Assimp source directory}")
work=${2:?new output directory}
mkdir "$work"
cd "$work"
cp -R "$source_tree" src
dxf=src/code/AssetLib/DXF/DXFLoader.cpp
blend=src/code/AssetLib/Blender/BlenderLoader.cpp
mf=src/code/AssetLib/3MF/D3MFOpcPackage.cpp
[[ $(grep -Fc "mRelations.push_back(relPtr);" "$mf") == 1 ]]
[[ $(grep -Fc 'bl.lines.push_back(pl_out);' "$dxf") == 1 ]]
[[ $(grep -Fc 'conv_data.materials_raw.push_back(p);' "$blend") == 1 ]]

# Record the post-insertion count on the element and on the source. Keep
# instrumentation identical in both builds, on a separate output stream.
sed -i '1i#include <cstdio>
/mRelations\.push_back(relPtr);/a\                    { auto* log = std::fopen("hits", "a"); if (!log) std::abort(); std::fprintf(log,"3MF %ld %ld\\n", mRelations.back().use_count(), relPtr.use_count()); std::fclose(log); }
' "$mf"
sed -i '1i#include <cstdio>
/bl\.lines\.push_back(pl_out);/a\            { auto* log = std::fopen("hits", "a"); if (!log) std::abort(); std::fprintf(log,"DXF %ld %ld\\n", bl.lines.back().use_count(), pl_out.use_count()); std::fclose(log); }
' "$dxf"
sed -i '1i#include <cstdio>
/conv_data\.materials_raw\.push_back(p);/a\                { auto* log = std::fopen("hits", "a"); if (!log) std::abort(); std::fprintf(log,"BLEND %ld %ld\\n", conv_data.materials_raw.back().use_count(), p.use_count()); std::fclose(log); }
' "$blend"
cmake -S src -B obj -DCMAKE_CXX_COMPILER=clang++ -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF \
  -DASSIMP_BUILD_BLEND_IMPORTER=ON -DASSIMP_BUILD_DXF_IMPORTER=ON -DASSIMP_BUILD_3MF_IMPORTER=ON -DASSIMP_NO_EXPORT=ON \
  -DASSIMP_BUILD_TESTS=OFF -DASSIMP_BUILD_ZLIB=ON -DASSIMP_WARNINGS_AS_ERRORS=OFF \
  -DBUILD_SHARED_LIBS=ON -DCMAKE_CXX_FLAGS=-Wno-unused-command-line-argument
cmake --build obj --parallel "${JOBS:-6}"
clang++ -std=c++17 "$here/assimp_blender_probe.cpp" -Isrc/include -Iobj/include -Lobj/bin -Lobj/lib \
  -lassimp -Wl,-rpath,"$PWD/obj/bin:$PWD/obj/lib" -o probe
mapfile -d '' -t cases < <(find src/test -type f \( -iname '*.3mf' -o -iname '*.blend' -o -iname '*.dxf' -o -path '*/DXF/lineTest' \) -print0 | LC_ALL=C sort -z)
run_probe() {
  : >hits
  ./probe "${cases[@]}" >"$1.log" 2>"$1.bin"
  mv hits "$1.hits"
}
run_probe baseline
sed -i "s/mRelations.push_back(relPtr);/mRelations.push_back(std::move(relPtr));/" "$mf"
sed -i 's/bl\.lines\.push_back(pl_out);/bl.lines.push_back(std::move(pl_out));/' "$dxf"
sed -i 's/conv_data\.materials_raw\.push_back(p);/conv_data.materials_raw.push_back(std::move(p));/' "$blend"
cmake --build obj --parallel "${JOBS:-6}"
run_probe variant
cmp baseline.log variant.log
cmp baseline.bin variant.bin
cmp <(cut -d' ' -f1 baseline.hits) <(cut -d' ' -f1 variant.hits)
wc -lc baseline.log baseline.bin
for phase in baseline variant; do
  echo "$phase hits (format, destination count, source count)"
  sort "$phase.hits" | uniq -c
done
grep ' ERR ' baseline.log || true
# Reject a vacuous pass if the corpus does not enter all three changed branches.
[[ ${#cases[@]} == 36 && $(wc -l <baseline.log) == 36 ]]
for format in DXF BLEND 3MF; do
  grep -q "^$format " baseline.hits
done
if grep -Ev '^(DXF|BLEND|3MF) 2 2$' baseline.hits || grep -Ev '^(DXF|BLEND|3MF) 1 0$' variant.hits; then
  echo 'Unexpected ownership counts' >&2
  exit 1
fi
