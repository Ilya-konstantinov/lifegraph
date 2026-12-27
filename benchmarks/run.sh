#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
base=$PWD
out="$base/build/public/${1:-current}"
mkdir -p "$out"
cd build/public
sha256sum "$base/build/lifegraph" > "$out/sha256"
(cd leveldb-1.23 && "$base/lifegraph" db/db_impl.cc --root leveldb::DBImpl -- -std=c++17 -I. -Iinclude -DLEVELDB_PLATFORM_POSIX -DLEVELDB_HAS_PORT_CONFIG_H=0) > "$out/leveldb.txt"
(cd spdlog-1.14.1 && "$base/lifegraph" src/spdlog.cpp --root spdlog::details::registry -- -std=c++17 -Iinclude -DSPDLOG_COMPILED_LIB) > "$out/spdlog.txt"
holdout() {
    local rc=0 name=$1
    shift
    "$base/lifegraph" "$@" > "$out/$name.txt" || rc=$?
    if (( rc > 1 )); then return "$rc"; fi
}
(cd leveldb-1.23 && holdout versions db/version_set.cc --root leveldb::VersionSet -- -std=c++17 -I. -Iinclude -DLEVELDB_PLATFORM_POSIX -DLEVELDB_HAS_PORT_CONFIG_H=0)
cd spdlog-1.14.1
for type in details::async_msg async_logger details::thread_pool details::periodic_worker; do
    holdout "${type##*::}" src/async.cpp --root "spdlog::$type" -- -std=c++17 -Iinclude -DSPDLOG_COMPILED_LIB
done
cd ../leveldb-1.23
flags=(-std=c++17 -I. -Iinclude -DLEVELDB_PLATFORM_POSIX -DLEVELDB_HAS_PORT_CONFIG_H=0)
holdout builder table/table_builder.cc --root leveldb::TableBuilder -- "${flags[@]}"
holdout builder_rep table/table_builder.cc --root leveldb::TableBuilder::Rep -- "${flags[@]}"
holdout compaction db/version_set.cc --root leveldb::Compaction -- "${flags[@]}"
holdout builder_linked table/table_builder.cc --root leveldb::TableBuilder::Rep --with-tu table/block_builder.cc -- "${flags[@]}"
"$base/lifegraph" db/version_set.cc --root leveldb::Compaction --flow leveldb::Compaction::ReleaseInputs -- "${flags[@]}" > "$out/release_flow.txt"
