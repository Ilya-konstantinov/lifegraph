#!/usr/bin/env bash
# Requires the pinned 1.23.tgz from benchmarks/fetch.sh. No writes to that tree.
set -euo pipefail
cd "$(dirname "$0")/.."
base="$PWD/build/sizes"
mkdir -p "$base"
if [[ ! -e "$base/commands.log" ]]; then out=$base; else out=$(mktemp -d "$base/run.XXXXXXXX"); fi
echo "Results: $out"
exec 3>"$out/commands.log"
BASH_XTRACEFD=3
set -x
archive="$PWD/build/public/1.23.tgz"
echo "9a37f8a6174f09bd622bc723b55881dc541cd50747cbd08831c2a82d620f6d76  $archive" | sha256sum --check
export CC=${CC:-clang} CXX=${CXX:-clang++}
{
    date -u
    "$CXX" --version
    cmake --version
    uname -smr
    grep -m1 'model name' /proc/cpuinfo || true
    cat /proc/loadavg || true
} >"$out/environment.txt"
cat >"$out/design.txt" <<'TXT'
Exploratory paired contrast. No earlier matching measurements in build/.
Gate: both arms must validate all iterator contents and print identical range sizes
before/after a manual compaction and after reopen. Any discrepancy aborts timing.
Control: pinned LevelDB 1.23. Variant: delete v->Ref() and v->Unref() in
GetApproximateSizes only. Same Release settings. See diff and hashes.
Six AB/BA pairs, separate processes. One caller on the same compacted logical data,
no compression, 10000 warmup calls, 100000 timed GetApproximateSizes calls with
one range per call cycling over fixed ranges. Setup and verification excluded.
CLOCK_BOOTTIME minus CLOCK_MONOTONIC detects pauses due to suspend on Linux.
Interrupted observations are marked and are not compared. No speedup inference.
TXT
for arm in control variant; do
    src="$out/$arm-src"
    mkdir "$src"
    tar -xzf "$archive" -C "$src" --strip-components=1
done
python3 - "$out" <<'PY'
from pathlib import Path
import difflib, sys
out = Path(sys.argv[1])
p = out/'variant-src/db/db_impl.cc'
original = p.read_text().splitlines(keepends=True)
for line, expected in [(1453, '  v->Ref();'), (1464, '  v->Unref();')]:
    if original[line - 1].rstrip() != expected:
        raise ValueError(f'Unexpected code on line {line}')
if not original[1448].startswith("void DBImpl::GetApproximateSizes("):
    raise ValueError('Unexpected enclosing function')
modified = [s for i,s in enumerate(original,1) if i not in (1453,1464)]
p.write_text(''.join(modified))
(out/'change.diff').write_text(''.join(difflib.unified_diff(
    original, modified, 'a/db/db_impl.cc', 'b/db/db_impl.cc')))
PY
for arm in control variant; do
    src="$out/$arm-src"
    build="$out/$arm-build"
    cmake -S "$src" -B "$build" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DBUILD_SHARED_LIBS=OFF -DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF \
        -DLEVELDB_INSTALL=OFF -DHAVE_SNAPPY=OFF -DHAVE_CRC32C=OFF -DHAVE_TCMALLOC=OFF \
        >"$out/$arm-config.log" 2>&1
    cmake --build "$build" --target leveldb --parallel 4 >"$out/$arm-build.log" 2>&1
done
# DRIVER
for arm in control variant; do
    "$CXX" -std=c++17 -O3 -DNDEBUG -pthread -I"$out/$arm-src/include" \
        benchmarks/leveldb_sizes.cpp "$out/$arm-build/libleveldb.a" -o "$out/$arm"
    "$out/$arm" check "$out/$arm-db" >"$out/$arm-sizes.csv"
done
cmp "$out/control-sizes.csv" "$out/variant-sizes.csv"
sha256sum "$archive" benchmarks/leveldb_sizes.{cpp,sh} "$out/change.diff" \
    "$out"/{control,variant}-src/db/db_impl.cc "$out"/{control,variant}-build/libleveldb.a \
    "$out"/{control,variant} "$out"/{control,variant}-sizes.csv >"$out/sha256.txt"
echo 'pair,position,arm,calls,total_ns,checksum,status' >"$out/timings.csv"
for pair in 1 2 3 4 5 6; do
    arms=(control variant)
    if (( pair % 2 == 0 )); then arms=(variant control); fi
    pos=0
    for arm in "${arms[@]}"; do
        pos=$((pos+1))
        row=$("$out/$arm" time "$out/$arm-db")
        echo "$pair,$pos,$arm,$row" >> "$out/timings.csv"
    done
done
sha256sum "$out/timings.csv" >>"$out/sha256.txt"
python3 - "$out/timings.csv" <<'PY' | tee "$out/summary.txt"
import csv, statistics, sys
with open(sys.argv[1]) as fp:
    rows = list(csv.DictReader(fp))
if len(rows) != 12 or len({r['checksum'] for r in rows}) != 1:
    raise ValueError('Missing results or checksums differ')
bad = {r['pair'] for r in rows if r['status'] != 'ok'}
print(f'Validated matching range sizes and checksums, {6-len(bad)} complete pairs')
data = {}
for arm in ('control','variant'):
    data[arm] = [int(r['total_ns']) / int(r['calls']) for r in rows
                 if r['arm'] == arm and r['pair'] not in bad]
for name, series in list(data.items()) + [('paired variant minus control',
            [v-c for v,c in zip(data['variant'],data['control'])])]:
    if series:
        print(f'{name} ns/call median={statistics.median(series):.2f}, range={min(series):.2f}..{max(series):.2f}')
PY
