#!/usr/bin/env bash
# LevelDB 1.23 on Linux. No downloads or modifications to the supplied source.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/.."
tree=$(realpath "${1:-build/public/leveldb-1.23}")
mkdir -p build
work=$(mktemp -d "$PWD/build/leveldb-raii-XXXXXXXX")
echo "Results in $work"
cp -R "$tree" "$work/original"
cp -R "$tree" "$work/unique"
patch -d "$work/unique" -p1 < benchmarks/leveldb_raii.patch
cp benchmarks/leveldb_raii.cpp "$work/probe.cpp"
cd "$work"
for mode in plain checked; do
  flags=()
  if [[ $mode == checked ]]; then
    flags=(-fsanitize=address -fno-omit-frame-pointer)
    cp -R original checked-src-original
    cp -R unique checked-src-unique
    # Instrument the two destructor entries only after the clean ABI comparison.
    python3 - <<'PY'
from pathlib import Path
for variant in ["original", "unique"]:
    for filename, tag, body in [
        ("table/table_builder.cc", "struct TableBuilder::Rep {",
         '~Rep() { std::fputs("rep\\n", stderr); }'),
        ("table/filter_block.h", "class FilterBlockBuilder {\n public:",
         '~FilterBlockBuilder() { std::fputs("filter\\n", stderr); }'),
    ]:
        path = Path("checked-src-" + variant, filename)
        code = path.read_text()
        assert code.count(tag) == 1
        path.write_text("#include <cstdio>\n" + code.replace(tag, tag + "\n  " + body))
PY
  fi
  for variant in original unique; do
    obj="$mode-$variant"
    src=$variant
    if [[ $mode == checked ]]; then src=checked-src-$variant; fi
    cmake -S "$src" -B "$obj" -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_CXX_FLAGS="${flags[*]}" -DBUILD_SHARED_LIBS=ON -DLEVELDB_BUILD_TESTS=OFF \
      -DLEVELDB_BUILD_BENCHMARKS=OFF -DHAVE_SNAPPY=OFF -DHAVE_TCMALLOC=OFF -DHAVE_CRC32C=OFF \
      >"$obj.config.log"
    cmake --build "$obj" --target leveldb --parallel 3 >"$obj.build.log"
    if [[ $mode == plain ]]; then
      nm -D --defined-only "$obj/libleveldb.so" | awk '{print $3}' | LC_ALL=C sort >"$obj.exports"
      c++filt <"$obj.exports" | grep -E '^leveldb::TableBuilder::[a-zA-Z~]' | grep -v '::Rep\*' >"$obj.builder"
    fi
    clang++ -std=c++11 -fno-rtti -DLEVELDB_SHARED_LIBRARY "${flags[@]}" -I"$src/include" \
      probe.cpp -L"$obj" -Wl,-rpath,"$PWD/$obj" -lleveldb -o "$obj/probe"
    mkdir "$obj/results"
    (cd "$obj/results" && ASAN_OPTIONS=detect_leaks=1 ../probe >summary 2>trace)
    cat "$obj/results/summary"
    head -1 "$obj/results/summary" >"$obj.layout"
    tail -n +2 "$obj/results/summary" >"$obj/results/tables"
    mv "$obj/results/summary" "$obj.summary"
    if [[ $mode == checked ]]; then
      printf 'rep\n%.0s' {1..4} >"$obj.expected"
      printf 'filter\nrep\n%.0s' {1..4} >>"$obj.expected"
      diff -u "$obj.expected" "$obj/results/trace"
    fi
  done
  diff -ru "$mode-original/results" "$mode-unique/results"
  if [[ $mode == plain ]]; then
    if ! cmp -s plain-original.layout plain-unique.layout; then
      echo "Layout or traits differ, review before adoption"
      cat plain-{original,unique}.layout
    fi
    diff -u plain-original.builder plain-unique.builder
    comm -23 plain-original.exports plain-unique.exports >removed
    comm -13 plain-original.exports plain-unique.exports >added
    wc -l plain-original.builder removed added
  fi
done
for variant in original unique; do
  cmp "plain-$variant.summary" "checked-$variant.summary"
done
echo "Matching table bytes, statuses, TableBuilder method names and checked destructor traces"
