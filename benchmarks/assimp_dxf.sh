#!/usr/bin/env bash
# Generate the pl edit, verify its scope and replay it in an isolated DXF build.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/.."
tree=$(realpath "${1:-build/public/assimp-5.4.3}")
tool=$PWD/lifegraph
mkdir -p build
work=$(mktemp -d "$PWD/build/assimp-dxf-XXXXXXXX")
echo "Results in $work"
cp -R "$tree" "$work/src"
cp benchmarks/assimp_dxf.{cpp,py} "$work/"
cd "$work"
source=src/code/AssetLib/DXF/DXFLoader.cpp
cp "$source" upstream.cpp
models=(src/test/models/DXF/*.dxf src/test/models-nonbsd/DXF/*.dxf)
cmake -S src -B obj -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF -DASSIMP_BUILD_DXF_IMPORTER=ON \
  -DASSIMP_NO_EXPORT=ON -DASSIMP_BUILD_TESTS=OFF -DBUILD_SHARED_LIBS=OFF \
  -DASSIMP_BUILD_ZLIB=ON -DASSIMP_WARNINGS_AS_ERRORS=OFF \
  -DCMAKE_CXX_FLAGS=-Wno-unused-command-line-argument >configure.log
grep -E 'Enabled importer formats: DXF *$' configure.log
"$tool" --core "$source" -p obj --copy-site "$source:457" --review-diff dxf.diff \
  --assume-stable-copies --cert-dir proofs --json review.json >review.log
cmp upstream.cpp "$source"
git apply --check dxf.diff

measure() {
  local name=$1
  cmake --build obj --parallel 3 >"$name.build.log" 2>&1 || { tail -40 "$name.build.log"; return 1; }
  clang++ -std=c++17 assimp_dxf.cpp -Isrc/include -Iobj/include obj/lib/libassimp.a \
    obj/contrib/zlib/libzlibstatic.a -o "$name.probe"
  "./$name.probe" verbose "$name.bin" "${models[@]}" >"$name.log" 2>"$name.trace"
  cmp original.log "$name.log"
  cmp original.bin "$name.bin"
}

measure original
git apply dxf.diff
python3 assimp_dxf.py prepare
measure generated
python3 assimp_dxf.py upstream
measure copy
./copy.probe null off.bin "${models[@]}" >off.log 2>off.trace
cmp original.bin off.bin
grep -v '^DXF: Unexpanded polycount' original.log | cmp - off.log
python3 assimp_dxf.py generated
measure reference
python3 assimp_dxf.py check
