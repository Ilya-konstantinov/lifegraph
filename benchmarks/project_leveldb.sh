#!/usr/bin/env bash
# Requires the pinned source from benchmarks/fetch.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
project=build/public/project-leveldb
CC=${CC:-clang} CXX=${CXX:-clang++} cmake -S build/public/leveldb-1.23 -B "$project" \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF -DLEVELDB_INSTALL=OFF
python3 - <<'PY'
import json
from pathlib import Path
import tempfile
import subprocess
db=Path("build/public/project-leveldb")
sources={e["file"] for e in json.loads((db/"compile_commands.json").read_text())}
assert sources
with tempfile.TemporaryDirectory() as work:
    for label in ("first","warm"):
        path=Path(work)/(label+".json")
        subprocess.run(["./lifegraph","--project",db,"--json",path,"--jobs","3"],check=True)
        index=json.loads(path.read_text())
        assert not index["errors"] and set(index["sources"])==sources
        if label=="warm":
            assert index["stats"]["hits"]==len(sources)
        pairs={(r["field"],tuple(r["targets"])) for r in index["bindings"]
               if index["records"][r["root"]]["name"]=="leveldb::TableBuilder::Rep"}
        assert pairs=={("data_block.options_",("options",)),("index_block.options_",("index_block_options",))},pairs
        print("LevelDB cross-file bindings OK",index["stats"])
PY
