#!/usr/bin/env bash
# Compare two distinct local-owner edits in Assimp 5.4.3.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/.."
tool="$PWD/lifegraph"
tree=$(realpath "${1:-build/public/assimp-5.4.3}")
mkdir -p build
work=$(mktemp -d "$PWD/build/assimp-material-XXXXXXXX")
echo "Results in $work"
cp -R "$tree" "$work/src"
cp benchmarks/assimp_material.{cpp,py} "$work/"
cd "$work"
cp src/code/AssetLib/Blender/BlenderLoader.cpp upstream.cpp
cmake -S src -B obj -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_CXX_COMPILER=clang++ -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF \
  -DASSIMP_BUILD_BLEND_IMPORTER=ON -DASSIMP_NO_EXPORT=ON -DASSIMP_BUILD_TESTS=OFF \
  -DBUILD_SHARED_LIBS=OFF -DASSIMP_BUILD_ZLIB=ON -DASSIMP_WARNINGS_AS_ERRORS=OFF \
  -DCMAKE_CXX_FLAGS=-Wno-unused-command-line-argument >configure.log
source=src/code/AssetLib/Blender/BlenderLoader.cpp
"$tool" --core "$source" -p obj --json analysis.json --review-diff changes.diff \
  --copy-site "$source:788" --copy-site "$source:943" >analysis.log
git apply --check changes.diff
for variant in original observer both; do
  python3 assimp_material.py "$variant"
  cmake --build obj --parallel 3 >"$variant.build.log"
  clang++ -std=c++17 assimp_material.cpp -Isrc/include -Iobj/include obj/lib/libassimp.a \
    obj/contrib/zlib/libzlibstatic.a -o "$variant.probe"
  "./$variant.probe" "$variant.bin" src/test/models/BLEND/*.blend >"$variant.log" 2>"$variant.trace"
  cmp original.bin "$variant.bin"
  cmp original.log "$variant.log"
done
python3 assimp_material.py check
# Replay the exact, uninstrumented output of the review command as well.
cp upstream.cpp "$source"
git apply changes.diff
cmake --build obj --parallel 3 >generated.build.log
clang++ -std=c++17 assimp_material.cpp -Isrc/include -Iobj/include obj/lib/libassimp.a \
  obj/contrib/zlib/libzlibstatic.a -o generated.probe
./generated.probe generated.bin src/test/models/BLEND/*.blend >generated.log 2>generated.trace
cmp original.bin generated.bin
cmp original.log generated.log
echo "Generated diff built and matched the reference import"
