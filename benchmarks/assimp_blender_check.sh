#!/usr/bin/env bash
# Manual implementation of the conditional plan on an isolated Assimp 5.4.3 copy.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source_tree=$(realpath "${1:?Assimp source directory}")
work=${2:?new output directory}
mkdir "$work"
cd "$work"
cp -R "$source_tree" src
cp "$here/assimp_blender_probe.cpp" probe.cpp
cmake -S src -B obj -DCMAKE_CXX_COMPILER=clang++ -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF -DASSIMP_BUILD_BLEND_IMPORTER=ON -DASSIMP_NO_EXPORT=ON -DASSIMP_BUILD_TESTS=OFF -DASSIMP_BUILD_ZLIB=ON -DASSIMP_WARNINGS_AS_ERRORS=OFF -DCMAKE_CXX_FLAGS=-Wno-unused-command-line-argument
cmake --build obj --parallel 7
clang++ -std=c++17 probe.cpp -Isrc/include -Iobj/include -Lobj/bin -Lobj/lib -lassimp -Wl,-rpath,"$PWD/obj/bin:$PWD/obj/lib" -o probe
./probe src/test/models/BLEND/*.blend >baseline.log 2>baseline.bin
python3 - <<'PY'
from pathlib import Path
src=Path('src/code/AssetLib/Blender/BlenderLoader.cpp')
hdr=src.with_suffix('.h')
def change(path,old,new):
 s=path.read_text()
 assert s.count(old)==1,old
 path.write_text(s.replace(old,new))
change(hdr,'std::shared_ptr<IOStream> stream;\n        std::shared_ptr<std::vector<char>> input;', 'std::unique_ptr<std::vector<char>> input;\n        std::shared_ptr<IOStream> stream;')
change(src,'FileDatabase file;\n    StreamOrError streamOrError = ParseMagicToken(pFile, pIOHandler);','StreamOrError streamOrError = ParseMagicToken(pFile, pIOHandler);\n    FileDatabase file;')
change(src,'std::make_shared<std::vector<char>>()','std::make_unique<std::vector<char>>()')
change(src,'return {stream, {}, {}};', 'return {{}, stream, {}};')
change(src,'return {stream, uncompressed, {}};', 'return {std::move(uncompressed), stream, {}};')
PY
cmake --build obj --parallel 6
./probe src/test/models/BLEND/*.blend >variant.log 2>variant.bin
cmp baseline.log variant.log
cmp baseline.bin variant.bin
wc -lc baseline.log baseline.bin
grep 'Compressed' baseline.log
python3 - <<'PY'
from pathlib import Path
rows=Path('baseline.log').read_text().splitlines()
compressed=[]
for path in Path('src/test/models/BLEND').glob('*.blend'):
    with path.open('rb') as f:
        if f.read(2)==bytes([31,139]):
            compressed.append(path)
            assert any(row.startswith(str(path)+' OK ') for row in rows),path
assert len(rows)==26 and len(compressed)==4
print('Gzip imports:',len(compressed))
print('Same errors:',[row for row in rows if ' ERR ' in row])
PY
