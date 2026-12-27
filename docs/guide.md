# Lifegraph user guide

Run the commands below from the Lifegraph project root unless a command specifies another working directory. For installation details and single-file examples, see [Running Lifegraph](#running-lifegraph).

## Whole-project analysis

```sh
./build.sh
./lifegraph --project /path/to/build
./lifegraph --project /path/to/build --jobs 3 --json build/index.json --dot build/project.dot
./lifegraph --project /path/to/build --root app::Engine --dot build/engine-types.dot
dot -Tsvg build/engine-types.dot -o build/engine-types.svg
```

Pass the path to `compile_commands.json` or its directory. For a CMake project, generate the database by running `cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON` from that project's root. Use new paths for JSON and DOT output.

The root class is optional. With `--root`, the console shows the selected class and the DOT graph includes its outgoing edges and reachable types. The JSON file still contains the entire project index.

### Reading project results

- **Index.** The JSON objects `records` and `functions` use Clang USRs as keys. Function template keys also include the definition's file and offset to distinguish overloads that share a USR. Function entries list statically resolved calls and field accesses. Lifegraph merges identical header definitions and some variations in inline calls. Conflicting definition summaries mark the project as partial.
- **Type graph.** An edge `A → B` represents a field of `A` associated with `B`. The graph covers direct fields and selected nested types, including `vector`, `map`, `unordered_map`, `array` and `optional`. A `[POSSIBLE CYCLE]` group is a strongly connected component of strong edges with at least one internal shared ownership edge. A cycle at the type level is insufficient evidence of a leak.
- **Bindings.** For `[BIND]`, Lifegraph combines direct constructor assignments with parameter substitutions across files. The JSON `bindings` entries include initialization sites and any static call chain found from the destructor. This chain indicates a possible access to a field of that type. Overwrites or multiple targets put the binding in `unknown`.
- **Destruction plans.** `[REVIEW]` marks a candidate for manual inspection. The `plans` section lists constraints that require one field to be destroyed before another. For classes with at most 15 fields, the planner selects a feasible order that minimizes adjacent swaps from the current order. For larger classes it uses a stable topological sort. If the constraints form a cycle, the planner records a closed path. Plans account for the extracted constraints and leave some consequences of changing object layout unmodeled.
- **Proofs.** For eligible functions, Lifegraph automatically uses Lean to check fields that receive a copy of a `shared_ptr`. Each entry in `proofs` applies to one function, even when several functions use the same class. Zero checks means there are no verified conclusions. To save a certificate, run a separate check with `--flow` and `--prove`.
- **Exit codes.** In project indexing mode, `0` means processing completed, possibly with warnings. Code `3` means the project is partial, for example because of a Clang error or conflicting configurations for one file. Such errors disable recommendations and proofs. Invalid CLI arguments return `2`. The `skipped` list names files with unsupported extensions.
- **Coverage.** Lifegraph parses the commands without running the compiler specified in the database. It supports a subset of Clang and GCC arguments. The selected build and visible definitions determine the scope of the index. Template specializations, indirect calls, third-party libraries, external owners and individual instances have limited coverage. The results cannot establish whole-program correctness.

### Caching and validation

By default, Lifegraph runs two processes in parallel and stores cached results in `.lifegraph-cache` beside the compilation database. Select a different directory with `--cache-dir PATH` or disable both reads and writes with `--no-cache`.

Cache validation accounts for the command arguments, working directory, analyzer binary, header search environment and fingerprints of files actually read, including system headers. Lifegraph rebuilds the project graph and proofs on each run. If newly added headers affect search order or `__has_include`, use a fresh cache directory or `--no-cache`.

```sh
./benchmarks/fetch.sh
python3 benchmarks/public_project.py
./benchmarks/project_leveldb.sh
```

After fetching the sources, the first test checks seven spdlog source files. The second uses a CMake compilation database for LevelDB with test and benchmark targets disabled. Both check a subsequent run with the cache enabled. [Project integration tests](../tests/project_integration.py) also cover a changed header, a field overwritten in another file, a compilation error, a binding reached through a destructor call and automatic Lean checks when Lean is available.

## Running Lifegraph

```sh
./build.sh
./lifegraph examples/engine.cpp --root Engine --dot build/engine.dot
./lifegraph examples/timeout.cpp --root Engine
./lifegraph examples/cycle.cpp --root Engine
./test.sh
```

For your own program, supply the source path and fully qualified class name. Flags after `--` go to libclang. Relative paths resolve from the working directory.

```sh
/path/to/lifegraph src/engine.cpp --root app::Engine -- -Iinclude -DMODE=1 -std=c++20
```

Lifegraph requires Bash, Python 3.10+, CMake 3.20+, a build tool such as Make or Ninja, Clang and libclang. It has been tested on Linux with Clang 22.1.8. By default, [build.sh](../build.sh) locates libclang using `clang++` and downloads missing C API headers from a pinned version of llvm-project into `.deps`. The build also uses `curl` and `sha256sum` to fetch and verify the nlohmann/json header when needed.

Set `CXX` to choose the compiler, `LIBCLANG` to supply the path to the shared library (`.so`) and `CLANG_INCLUDE` to point to a directory containing `clang-c/Index.h` and skip downloading Clang headers. The `lifegraph` launcher queries `CXX` for system header paths.

The wrapper configures CMake in `build/cmake` and puts the executables in `build/`. Set `CMAKE_BUILD_PARALLEL_LEVEL` to change the default of six jobs. To rebuild just the scanner or the memory interpreter after editing sources, run either command.

```sh
cmake --build build/cmake --target lifegraph
cmake --build build/cmake --target memory-analysis
```

For a standalone build, CMake looks for installed headers or headers already downloaded into `.deps/`. Pass `-DCLANG_INCLUDE=...`, `-DJSON_INCLUDE=...` and `-DLIBCLANG=...` for custom locations. Standalone builds place binaries in the chosen binary directory. The Python launcher expects the wrapper layout.

```sh
cmake -S . -B build/native -DCMAKE_CXX_COMPILER=clang++
cmake --build build/native --parallel 6
ctest --test-dir build/native --output-on-failure
```

DOT output requires a new file. In single-file mode, exit code `0` means analysis completed, including partial analysis, `1` indicates a cycle in the model and `2` indicates an input or output error.

## Reading single-file output

A destruction arrow `A → B` means the planner proposes destroying `A` before `B`. For ordinary fields, declare `B` first. For smart pointers, the order in which handles are reset can differ from the order in which the underlying resources are destroyed.

- Lifegraph searches component fields one level below the root. It matches types through Clang and recognizes direct assignments such as `scene->renderer = renderer` in constructor bodies. An assignment provides evidence at a single point in the program. A type match alone cannot justify recommending a switch to `T*`.
- Destructor references include line numbers. The conservative model assumes a component may need its nested reference until the end of its lifetime. The analyzer tracks references to other fields in default member initializers and constructor initializer lists. It also follows calls to methods of the same class from the destructor.
- The planner selects the available field closest to the start of the original destruction order. `[CYCLE]` reports a closed path. Type matches can produce spurious cycles. `[PARTIAL]` indicates missing information or a possible change in ownership.
- `[REVIEW]` calls for manual inspection. Compare [engine.cpp](../examples/engine.cpp) with the handwritten [by_value.cpp](../examples/by_value.cpp). The latter binds references to fields of the same object and disables copying and moving `Engine`.
- For `queue.submit([r = renderer] {...})`, Lifegraph inspects the destructor body, including direct calls to the class's own nonvirtual methods with no arguments. An unknown operation, recursion or branching prevents a `[JOIN]` conclusion. `[JOIN]` assumes that `stop` prevents new submissions, `join` waits for every task, neither operation throws and the reference stays within the task. `[TIMEOUT]` allows work to continue after `join_for`. `[UNKNOWN]` indicates insufficient information. Method names alone cannot establish these semantics.

## Limitations

The main single-file analysis uses one source file. Additional sources can supply constructors and evidence of writes. Coverage of execution paths, ownership through containers, arbitrary interprocedural relationships, external copies, exceptions, escaping addresses and synchronization is incomplete. Detection of `reset` and assignments is heuristic. Raw pointer fields are possible borrows.

Before switching to storage by value, check construction requirements, polymorphism, move semantics, ABI compatibility and the side effects of reordering. Single-file analysis does not generate patches or guarantee safety.

The [delayed task test](../tests/delayed.cpp) holds a task until the main thread lets it proceed. The variant without a strong capture checks availability with `weak_ptr::lock()` to observe expiration without undefined behavior. It exercises a specific scenario. Other schedules remain untested.

## Shutdown stages

```sh
./lifegraph examples/staged.cpp --root Engine
./lifegraph src/main.cpp --root app::Engine -p build
```

A cycle still returns exit code `1` even if Lifegraph finds a `[STAGES]` alternative. The search minimizes the number of edges removed among recognized explicit assignments. It considers public, nonvirtual, zero-argument `noexcept` methods named `detach*` whose sole operation is a call to `reset()` on the corresponding field. The planner excludes classes with base classes or a custom, non-defaulted destructor. The search stops without a proposal after 4,096 states. The model leaves some accesses from other objects unchecked.

`[CLEANUP]` lists individual operations in the destructor and `shutdown` bodies, expanding visible direct calls to methods of the same class. The list follows source order. Branch and loop labels describe syntax. The model omits early exits, some exceptional behavior and the full semantics of calls. `[COPY]` marks an assignment to a container element such as `map[key] = field`. Sharing may end after that statement.

The `-p` option accepts a compilation database or its directory. Each source file must have exactly one entry. Lifegraph supports a subset of POSIX-style flags, including header paths, definitions and the language standard. It rejects unknown options and response files. Commands in the database are never executed. Paths in flags following `--` resolve relative to the compilation directory.

## Checking public projects

```sh
./build.sh
./benchmarks/fetch.sh
./benchmarks/run.sh reproduction
python3 benchmarks/check.py reproduction
```

The fetch script downloads LevelDB 1.23 and spdlog 1.14.1 and verifies SHA-256 checksums. Start with an empty `build/public` for a clean run. Each example is analyzed as a C++17 translation unit without executing external programs from the downloaded repositories. The checks compare specific observations against JSON expectations in [benchmarks](../benchmarks/). The example commands write to `build/public/reproduction`. In the development workspace, `build/public/final` contains saved results. The `baseline`, `pilot` and `final` directories represent different development stages.

## Tracking addresses across files

```sh
./benchmarks/fetch.sh
d=build/public/leveldb-1.23
./lifegraph "$d/table/table_builder.cc" --root leveldb::TableBuilder::Rep \
  --with-tu "$d/table/block_builder.cc" -- -std=c++17 -I"$d" -I"$d/include" \
  -DLEVELDB_PLATFORM_POSIX -DLEVELDB_HAS_PORT_CONFIG_H=0
```

Repeat `--with-tu` to include definitions from additional source files. With `-p`, each source file needs its own database entry. Flags after `--` apply to every command and resolve relative to that command's working directory. The project's build configuration must be consistent. A missing constructor definition produces `[UNKNOWN]` for unresolved bindings.

`[BIND]` shows a binding at initialization. `[WRITE]` indicates a possible overwrite and prevents treating that binding as permanent. An overwrite can still escape detection through aliases, pointers, templates, external calls or other paths. Write detection conservatively combines distinct instances of the same field. For `shared_ptr`, the analyzer records a copy of the value, which may be empty.

In [constructors.cpp](../src/analysis/constructors.cpp), a constructor with identifier `k` has a partial summary `S(k, f) = (i, transfer kind)`. It describes how formal parameter `i` initializes field `f`. At a call to the constructor of component `r`, Lifegraph substitutes the actual argument `aᵢ` and stores the result under the pair `(r, f)`. For example, `data_block.options_` and `index_block.options_` have different values of `r`. Conflicting bindings or incomplete call information leave the result unknown. Supported cases include components stored by value and direct initialization from a field address, an lvalue reference or a simple `shared_ptr` copy. Factories and arbitrarily deep constructor chains are outside the model.

The model uses a special case of the substitution in [Dillig et al., PLDI 2011, §4.3.3, figures 12–13](https://www.cs.utexas.edu/~isil/pldi068-dillig.pdf#page=8). [Clang's MemRegionManager::getFieldRegion](https://clang.llvm.org/doxygen/MemRegion_8cpp_source.html#l01277) also distinguishes fields by their containing object. Lifegraph does not implement the paper's full symbolic heap model or its proofs.

To compare Clang Static Analyzer with GCC `-fanalyzer`, run `python3 benchmarks/oracle.py`. The script checks seven explicit equality assertions in a synthetic example, including two after an overwrite. Set `ORACLE_CLANGXX` and `ORACLE_GXX` to choose the compilers. Run Lifegraph on the same file with `./lifegraph benchmarks/oracle.cpp --root Rep`. The default output shows initial bindings and the write site. Add `--flow probe` to compute values after the write. [The identity test](../tests/identity.py) separately compares results with addresses observed in a running C++ program.

## Pointer state in a single function

```sh
./lifegraph examples/ownership_flow.cpp --root Scene --flow unload
./lifegraph benchmarks/oracle.cpp --root Rep --flow probe
python3 benchmarks/compare_flow.py
```

Use `--flow` to analyze one free function or method by qualified name in the main source file or its headers. The name must identify a single definition. Overloads with the same name cannot be distinguished. The function must either construct a local object of the root type without arguments or work with `this`.

For a new object the analysis uses direct bindings of nested pointers from initializer lists when the constructor body is empty. At method entry it treats fields as unknown. External copies are outside the model.

- `[SET]` reports the result of a write. `[MOVE]` records a `shared_ptr` transfer and the empty source. The value `alloc#N` represents a call to `std::make_shared` without arguments. A question mark means the target is unknown.
- `[SOLE]` identifies the only visible owner left after another field changes. `[DROP]` marks a path where the last visible owner disappears while a raw address remains in a field. Check where that address is used before replacing a `shared_ptr`. This label alone cannot establish a defect.
- `[EXIT]` combines values at normal exits before implicit destruction. `[EVAL]` answers explicit `clang_analyzer_eval` pointer equality queries. [compare_flow.py](../benchmarks/compare_flow.py) runs the comparison with Clang and GCC.
- `[HAVOC]` means that a call through a raw pointer to a zero-argument method returning `void` discards all tracked values on that branch. A later write can restore information. See `build/public/flow/release_flow.txt` for the LevelDB example.
- Supported operations include direct field assignments, simple `if/else` statements using Boolean parameters and address comparisons, early `return` without a value, `get()`, `reset()`, copies and `std::move` between `shared_ptr` fields. The interpreter keeps up to 256 paths separate. Loops, nested local objects, most calls and other unsupported operations end analysis with `[UNKNOWN]` and exit code `3`. This mode is incompatible with `--dot`.

Coverage extends to direct fields and one nested level. Arbitrary aliases, custom deleters, implicit calls, exceptions and other threads can introduce unmodeled effects. The interpreter cannot certify automatic refactoring.

## Checking a single shared_ptr replacement with Lean

```sh
./build.sh
./lifegraph examples/proof.cpp --root Scene --flow guarded --prove view --certificate build/Guarded.lean
./lifegraph examples/proof.cpp --root Scene --flow premature --prove view
./lifegraph examples/proof.cpp --root Scene --flow unsupported --prove view
```

Pass the field name without an object prefix. This mode leaves source files unchanged. It requires Python 3.10+ and Lean 4.12.0. Lifegraph first looks for `.deps/lean-4.12.0-linux/bin/lean`, then for `lean` on `PATH`. In a fresh checkout on Linux x86_64, run `formal/prepare-lean.sh`. On NixOS, set `PATCHELF` if `patchelf` is missing from `PATH`.

The `--certificate` option writes self-contained Lean source to a new file. Check it with `lean -DwarningAsError=true build/Guarded.lean` or the local Lean binary. Each certificate describes specific traces. Regenerate it after changing the C++ source.

| Result | Exit code | Meaning |
| --- | --- | --- |
| `[MODEL SAFE]` | 0 | Lean checked that object lifetime is preserved after every step and accesses are valid on each extracted trace. |
| `[MODEL UNSAFE]` | 1 | On at least one path, the candidate becomes the only nonempty field after some step. The transformation would release the object earlier, even if no later reads occur. The certificate proves the state at this prefix equals a singleton list and refutes the specification. |
| `[UNKNOWN]` | 3 | The code exceeds the supported subset, the original trace accesses an empty pointer or the proof could not be verified. |

CLI and source parsing errors return `2`.

### Model

State `S` holds the indices of nonempty fields. After a successful `make_shared`, only field `0` is occupied. The candidate `c` must differ from `0`. The operation `copy d s` sets the occupancy of `d` to that of `s`, `clear d` empties `d`, and `use d` requires `d` to be nonempty. Copying from `c` is forbidden. After transformation, `c` obtains its address through `get()`, resets to `nullptr` and no longer contributes to the reference count. Every prefix must satisfy

```text
(S ≠ ∅) ↔ (∃ i ∈ S, i ≠ c).
```

In [Check.lean](../formal/Check.lean), `check_iff` relates the executable check to a statement quantified over all prefixes of a list of arbitrary length. The theorem `transformed_uses_valid` establishes that a strong owner exists at every permitted access. To check the original program, the verifier selects a candidate index known to be absent. Python searches for a counterexample and prepares proof obligations for Lean. If Lean fails, the result stays unknown.

### Trust boundary

[extract.cpp](../src/analysis/extract.cpp) accepts a free `void` function with zero to six named `bool` parameters. Its first statement creates one automatic object of a simple `struct` type. Every field has the same type `std::shared_ptr<T>`, where `T` is either empty or a simple structure with `int` fields. The second operation assigns `std::make_shared<T>()` to one field.

Subsequent operations may include direct copies between fields, `reset()`, accesses such as `(void)s.view->value`, `if/else` on a parameter or its negation, blocks and `return`. The model includes reverse field destruction order at exit. Limits are 64 fields and 128 events per path, including destruction.

Lean checks a property of event lists. C++ parsing, the correspondence between events and source, argument enumeration and field numbering remain outside the proof. The result covers the checked traces only. It leaves questions about observable `use_count()`, exceptions, concurrency and ABI unresolved. Do not extrapolate it to other uses of the same class.

### Tests

```sh
python3 tests/proof_runtime.py
python3 tests/proofs.py
```

The first test compares the Python diagnostic interpreter with two actual C++ objects observed via `weak_ptr`. It covers all 22,621 traces of length at most four with three fields and permitted copy sources. The diagnostic interpreter stops at the first violation. The CLI additionally checks the full original trace for validity. The second test exercises CLI integration with Lean, rejection of a tampered claim and the effect of field declaration order.
