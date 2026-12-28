# Whole-project core coverage

[The benchmark](../benchmarks/core_projects.py) checks what the typed core
reported for four compilation databases. It validates the inventory and
selected review findings. There is no target number of `UNKNOWN` entries.

## Run or inspect

From the repository root, run fresh analyses with up to two project
processes in parallel.

```sh
python3 benchmarks/core_projects.py --jobs 2
```

The default is one fresh scan at a time. Each fresh run prints a new
`build/core-projects-*` directory containing `NAME.json` and `NAME.log` for
`spdlog`, `leveldb`, `assimp` and `abseil`. Pass that directory to
`python3 benchmarks/core_projects.py --reports DIR` to check the results
again without launching Lifegraph.
Both modes require the compilation databases. Use `--public DIR` to look
under `DIR/project-NAME/compile_commands.json` instead of `build/public`.

## Inputs

Use Python 3.10 or later. Fresh scans require a [built core](core.md),
trusted source trees and the generated headers and compiler arguments
for each build. The reference setup uses spdlog 1.14.1, LevelDB 1.23,
Assimp 5.4.3 and Abseil 20240722.0. [fetch.sh](../benchmarks/fetch.sh)
supplies spdlog and LevelDB. Place the other two local releases in the
directories below. The following commands prepare databases from those
trees. Use a CMake generator that exports compilation commands.

```sh
python3 benchmarks/public_project.py --prepare
p=build/public
export CC=clang CXX=clang++ CMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake -S "$p/leveldb-1.23" -B "$p/project-leveldb" \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DLEVELDB_BUILD_TESTS=OFF \
  -DLEVELDB_BUILD_BENCHMARKS=OFF -DLEVELDB_INSTALL=OFF
cmake -S "$p/assimp-5.4.3" -B "$p/project-assimp" \
  -DASSIMP_BUILD_TESTS=OFF -DASSIMP_BUILD_ZLIB=ON
cmake -S "$p/abseil-cpp-20240722.0" -B "$p/project-abseil" \
  -DCMAKE_CXX_STANDARD=17 -DABSL_BUILD_TESTING=OFF -DABSL_PROPAGATE_CXX_STD=ON
```

## Reading the table

The following example comes from the four saved reference reports.
Configuration, source and analyzer changes can alter these values.

| Project | C++ TU | Skipped | Conflicts | Entries | LIVE | CONDITIONAL | INVALID | MAYBE | UNKNOWN |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| spdlog | 7 | 0 | 0 | 379 | 12 | 38 | 0 | 0 | 329 |
| LevelDB | 39 | 0 | 0 | 853 | 2 | 104 | 0 | 2 | 745 |
| Assimp | 228 | 19 | 6 | 6,497 | 36 | 779 | 0 | 8 | 5,674 |
| Abseil | 155 | 0 | 7 | 3,535 | 158 | 321 | 0 | 9 | 3,047 |

* Translation units are distinct resolved C++ source paths in the database.
  The script checks the reported count and the exact list of skipped C files.
  JSON reports do not identify every analyzed translation unit individually.
  Matching counts cannot establish source revision or compiler flag identity.
* Entries are linked definitions selected as separate roots. The script
  matches IDs, names and locations between findings and IR, rejects
  duplicates and checks that `entry_scope` selects every definition with
  no root filter. Conflicting function IDs must appear once in the conflict
  list and have `UNKNOWN` findings. They already contribute to the entries
  and status totals.
* [The five statuses](core.md#reading-the-result) describe the core's
  modeled paths. An unsupported effect, a budget limit or a quarantined
  definition can prevent a conclusion. The table cannot establish execution
  coverage, defect rates, or completeness of the extractor. Synthetic
  lifecycle analyses and audit records do not add function entries.

Across these builds, 9,795 of 11,264 entries stopped early. The
[first stopping point](core.md#reading-the-result) was an unsupported
operation for 6,357 entries, a whole definition for 2,672, a link failure
for 518, an execution limitation for 235 and an exploration limit for 13.
Of those 9,795 entries, 1,109 stopped inside a callee. The benchmark
reconstructs both totals from the per-entry records. Resolving a first
obstacle can expose another one.

For example, the Blender material copies occur at lines 788 and 943 of
`BlenderLoader.cpp`. The interpreter first stops at line 728 while
processing a Blender vector. The DXF loop at line 457 of `DXFLoader.cpp`
has a different obstacle. The call to `DefaultLogger::isNullLogger`
stops at `DefaultLogger.cpp:235`. Local copy checks can still describe
those opportunities under explicit assumptions.

The checks also require the [LevelDB implementation pointer](leveldb.md)
`TableBuilder::rep_` to remain a manual ownership review. For Assimp they
distinguish the [Blender](assimp_material.md) handle reference at line 788
from the pointee borrow at 943 and check the [DXF](assimp_dxf.md) range
reference at 457. Each local copy still requires a lifetime review.
[CollectionChild::prev](assimp.md) must appear as a field review without
edit authorization. These are source-specific regressions. None of the
checks authorizes a rewrite or confirms that a runtime path was reached.
