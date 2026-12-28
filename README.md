# Lifegraph

Lifegraph analyzes ownership and destruction order in C++ projects. It uses libclang to follow references across translation units, reports where a shared owner could become a borrow, and suggests an order for releasing resources. Selected checks can produce replayable Lean certificates.

## Quick start

Run from the project root on Linux with Bash, Python 3.10+, CMake 3.20+, Make or Ninja, a C++20 compiler, Clang and libclang. The first build downloads missing headers into `.deps/` and uses `curl` and `sha256sum`. See [build options](docs/guide.md#running-lifegraph) for custom toolchains.

```sh
./build.sh
./lifegraph examples/engine.cpp --root Engine
```

The [example](examples/engine.cpp) has three members. The scene uses the renderer, which uses the device. Lifegraph proposes declaring them in the order `device`, `renderer`, `scene` so they are destroyed in the reverse order.

For a CMake project, generate a compilation database and pass its directory to Lifegraph.

```sh
cmake -S /path/to/project -B /path/to/project/build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
./lifegraph --project /path/to/project/build --json build/index.json
```

Use a new path for each output file. Run `./lifegraph --help` for the full CLI.

## Typed ownership core

The [C++ core](docs/core.md) follows object lifetimes through Clang control-flow graphs across translation units. It models owners, observers, transfers, allocation, destruction and selected container operations. The experimental mode requires the LLVM and Clang C++ development files. The existing analysis modes remain available.

```sh
LIFEGRAPH_CORE=ON ./build.sh
./lifegraph --core --project examples/core
./lifegraph --core examples/core_release.cpp
./lifegraph --core examples/retention.cpp
./lifegraph --core examples/shutdown.cpp
./lifegraph --protocol examples/protocol.json
```

The [shutdown example](docs/protocol.md) deliberately permits releasing a field while a callback is active. The last command prints a counterexample and exits with code 1. The retention example shows ownership cycles, release layers and alternative field changes. Check each plan's entry coverage and assumptions before changing source code.

### Review a source change

Choose the local copy in [preview](examples/core/client.cpp). Lifegraph checks the selected edit in memory with the original build flags and writes a unified diff. The input files stay unchanged.

```sh
./lifegraph --core --project examples/core \
  --copy-site examples/core/client.cpp:5 \
  --review-diff build/preview.diff --json build/preview.json
git apply --check build/preview.diff
```

See [copy review](docs/copy_audit.md) for the distinction between parsing a patch, replaying lifetimes and checking a conditional count certificate. For the deletion example, the [release planner](docs/release_order.md) recommends releasing the writer before the sink. It checks other modeled clients of the same fields.

### Findings on public projects

In [four whole-project runs](docs/core_projects.md), the core processed 429 C++ translation units. It returned `UNKNOWN` for 9,795 of 11,264 extracted function entries. Each incomplete entry records its first blocking effect and the call chain leading to it. The local findings below have their own assumptions.

| Case | What the check establishes |
| --- | --- |
| [LevelDB 1.23](docs/count_cfg.md) | Under an explicit lock and stable-owner contract, remove a matching `Ref` and `Unref` in `GetApproximateSizes`. Removing a required helper contract withdraws the suggestion. |
| [Assimp Blender](docs/assimp_material.md) | Two temporary material owners have individual conditional certificates. Instrumented and uninstrumented imports check the proposed changes. |
| [Assimp DXF](docs/assimp_dxf.md) | A range reference avoids a converting copy in a logging loop. A null-logger control never visits the loop. |
| [Assimp object links](docs/assimp.md) | A converter fixture retains a reciprocal list after cleanup. Keeping a separate tail owner distinguishes a weak back link from a raw pointer. |

## Explore the examples

| Goal | Command |
| --- | --- |
| Inspect a field dependency cycle | `./lifegraph examples/cycle.cpp --root Engine` |
| Trace calls across files | `./lifegraph --project examples/architecture` |
| Find a common owner | `./lifegraph --project examples/promotion --synthesize` |
| Explore storage reuse | `./lifegraph --project examples/infer --synthesize` |
| Check a borrow in Lean | `./lifegraph examples/proof.cpp --root Scene --flow guarded --prove view` |

For proof-backed modes, install Lean 4.12.0 on `PATH` or run `./formal/prepare-lean.sh` on Linux x86-64. Run `./test.sh` to build and test. Tests that require Lean are skipped if it is unavailable.

## Interpreting results

**REVIEW** identifies a candidate for manual inspection. **UNKNOWN** means that the available evidence or analysis budget was insufficient. A project may still have useful local findings when the global plan is unknown.

Lean certificates establish claims about the extracted model under its assumptions. Extraction, unobserved aliases, external effects and the behavior of a rewritten C++ program require separate review. Lifegraph leaves the input sources unchanged.

## Documentation

- [Typed core](docs/core.md) explains the model, branch handling, coverage and budgets.
- [Joint replay](docs/joint.md) and [external owners](docs/retention.md) explain combinations of local and field edits.
- [Lifecycle](docs/lifecycle.md) and [standard types](docs/standard_types.md) document supported construction, cleanup and borrowing.
- [Count certificates](docs/count_certificate.md) and [control classes](docs/control.md) describe what Lean verifies.
- [User guide](docs/guide.md) covers project indexing, output, shutdown stages, tracing and Lean checks.
- [Plan synthesis](docs/synthesis.md) explains the memory IR, ownership choices, storage regions and proof boundaries.
- [Ownership contracts](docs/ownership.md) covers custom handles, concurrency, profiling and review patches.

## Source layout

| Directory | Contents |
| --- | --- |
| [src/app/](src/app/) | Core request orchestration and JSON reporting |
| [src/graph/](src/graph/) | [Type cycles, logical reachability, storage retention and ownership proposals](docs/core.md#graph-analysis) |
| [src/core/](src/core/) | Typed CFG, interprocedural execution, ownership constraints and arena placement |
| [src/frontend/](src/frontend/) | libclang cursor traversal and field types |
| [src/analysis/](src/analysis/) | Constructor summaries, dependencies, shutdown planning, flow analysis and trace extraction |
| [src/project/](src/project/) | Per-function extraction passes and serialization of translation unit facts |
| [src/memory/](src/memory/) | Memory IR interpreter, optimizer and ownership transfer checks |
| [include/lifegraph/](include/lifegraph/) | C++ headers for analysis, search and profiling |
| [python/lifegraph/](python/lifegraph/) | Project indexing, ownership models, plan synthesis and Lean adapters |
| [formal/](formal/) | Lean definitions, proofs and local setup |
| [scripts/](scripts/) | Build helpers |
| [examples/](examples/) | C++ fixtures, compilation databases, contracts and traces |
| [tests/](tests/) | Unit, integration and regression tests |
| [benchmarks/](benchmarks/) | Reproducible experiments and reference data |

Generated binaries, reports and benchmark checkouts go in `build/`. The project scanner writes `.lifegraph-cache/` next to the compilation database unless you pass `--cache-dir` or `--no-cache`.

## Development

The [typed core](docs/core.md#data-flow) lowers Clang control-flow graphs to a linked program. Its interpreter keeps the branch worklist in [execution.cpp](src/core/execution.cpp) and handles [calls](src/core/execute_calls.cpp), [heap lifetimes](src/core/execute_heap.cpp), [fields](src/core/execute_fields.cpp) and [ownership operations](src/core/execute_owners.cpp) separately. The [CLI](python/lifegraph/core.py) runs the analysis and [formats the report](python/lifegraph/core_report.py).

[The CMake targets](CMakeLists.txt) keep the Clang scanner and the memory interpreter separate. The scanner links `project`, which uses `analysis` and `frontend`. The interpreter links only `memory`. Add new translation units to the corresponding library. See [build options](docs/guide.md#running-lifegraph) for standalone and incremental builds.

The [CLI](python/lifegraph/cli.py) passes compilation commands to the scanner. The [project pipeline](python/lifegraph/project/pipeline.py) merges its facts, runs the selected analyses and writes reports. [Formal adapters](python/lifegraph/formal/) generate and check Lean certificates.

After `./build.sh`, run `ctest --test-dir build/cmake --output-on-failure` for native tests or `./test.sh` for the full suite. For Python style checks, use `ruff check python` and `ruff format --check python`. Ruff is optional.
