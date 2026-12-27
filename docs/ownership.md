# Ownership contracts, lifetimes, and measurements

Run the commands below from the repository root. Start with [explicit ownership contracts](#explicit-ownership-contracts) to classify a custom handle or with [a manual trace](#checking-a-model-without-c) to check a small example independently of the C++ extractor.

## Two threads in C++

```sh
./build.sh
./lifegraph --project examples/threads --contracts examples/threads/contracts.json \
  --json build/launches.json --cert-dir build/launch-proofs
```

The [example](../examples/threads/) spans two translation units. Its [contract](../examples/threads/contracts.json) specifies the resource operations, the owning field, and the method that replaces the current object with a new generation. Lifegraph extracts worker names, operation order, and mutex identity from C++ and derives the possible schedules. It knows the semantics of `std::mutex::lock` and `std::mutex::unlock`. To describe a custom mutex, add `"mutexes":{"Gate":{"lock":"enter","unlock":"leave"}}` to `concurrency`.

The `closed_joined_pair` mode supports a free function with signature `void(State*)`, two direct `std::thread` constructions using the same pointer, and two calls to `join` after both threads start. Lifegraph resolves the worker functions by Clang USR, so their definitions may be in other files.

The model allows a single shared owning field with one initial reference. Loading the pointer and immediately acquiring a reference form one operation under a mutex. The same mutex must protect release and replacement. Replacement releases the field's reference and installs a fresh object. A local pointer still refers to the previous generation.

The model assumes straight-line bodies, sequential consistency, successful thread startup and completion, and no exceptions, hidden effects, or external participants. A contracted `use` operation leaves the reference count unchanged and does not publish the address.

In the JSON output, `ownership.launches` records the launch context, the reconstructed programs, source locations for each step, the number of schedules, and any counterexample events with line numbers. The `checks` array covers individual substitutions first, then the combined substitution. The last verdict is the overall result for this launch. The worker's separate entry in `ownership.results` may still be `UNKNOWN` because other callers might provide different guarantees.

Unsupported launches with a local `std::thread` receive `UNKNOWN`. Other launch mechanisms may introduce concurrency even when the index contains no launch records.

In `together`, the substitution passes both schedules. In `interrupted`, one of six schedules lets the writer release the last external reference before the read. Lean checks the events projected onto the resource. The theorem leaves C++ extraction, interleaving coverage, and the validity of the contracts as assumptions.

## Joint removal and patches

```sh
python3 python/ownership_minimize.py examples/minimize.json --certificate build/minimum.lean
./lifegraph --project build/public/project-leveldb --contracts benchmarks/leveldb-protected.json \
  --json build/review-index.json
python3 python/ownership_patch.py build/review-index.json \
  --site build/public/leveldb-1.23/db/db_impl.cc:1453 --out build/review.diff
git apply --check build/review.diff
```

[The minimizer](../python/lifegraph/ownership/minimize.py) solves a minimum-weight covering problem. For every path prefix where only candidate references remain, the plan must keep at least one of them. The input describes paths for one resource, reference names, and optional operation costs. Each acquire/release pair contributes its cost across all supplied paths, including repeated occurrences. Weights are relative. Exact search establishes minimality. Lean checks that the chosen set is feasible. Reaching a search limit yields `UNKNOWN`.

In project mode, `ownership.optima` covers functions with multiple verified candidates. Lifegraph keeps contexts and resources separate.

Generate a fresh index from your checkout before creating a patch. The [patch generator](../python/lifegraph/ownership/patch.py) rechecks the SHA-256 digest of the target file, source positions, the indexed function body, the contract, and the Lean certificate. It supports conditional recommendations from the isolated and protected modes for standalone lines such as `p->method();`.

Check that headers, other source files, flags, and contracts are still current. The generator writes a diff and leaves the C++ files untouched. Refresh the index after changing the project. Verify several removals together before applying separate patches as a group.

## Storage placement and profiling

```sh
./lifegraph --project examples/storage --regions --json build/storage.json
python3 python/ownership_regions.py examples/regions.json
clang++ -std=c++20 -pthread -Iinclude examples/profile.cpp -o build/profile
build/profile > build/profile.json
python3 python/ownership_regions.py build/profile.json
```

The `--regions` option extracts direct `new` and `delete` operations on simple POD objects in straight-line, parameterless free functions returning `void`. It supports assigning integer literals to `int` fields. Passing an address to an external function counts as an escape. The extractor skips functions outside this subset.

[Explicit traces](../examples/regions.json) support `alloc`, `use`, `escape`, and `free`, with optional nondecreasing timestamps. The first-fit allocator reuses an address only after `free`. An independent check verifies alignment and rules out simultaneous overlap in time and address space. Comparing the result with an arena that never reuses storage does not estimate actual resident set size. A measured gap between last use and release is insufficient evidence for earlier destruction.

[The profiling header](../include/lifegraph/ownership_profile.hpp) provides manual instrumentation through `lifegraph::OwnershipProfile`. Include `<lifegraph/ownership_profile.hpp>` with `-Iinclude`, as shown in [profile.cpp](../examples/profile.cpp). Each call to `alloc` creates a generation ID. The `pin` and `drop` events track additional references. JSON output contains counters by thread and generation and a `steady_clock` timeline. Recording all events in memory under a mutex affects the observed timings. One run cannot establish path coverage, and the reported sizes exclude allocator overhead.

## Project-wide ownership operations

```sh
./build.sh
./benchmarks/fetch.sh
./benchmarks/project_leveldb.sh
./lifegraph --project build/public/project-leveldb --contracts benchmarks/leveldb-1.23.json
./lifegraph --project build/public/project-leveldb --contracts benchmarks/leveldb-protected.json \
  --json build/holds.json --cert-dir build/hold-proofs
python3 benchmarks/ownership_leveldb.py
```

The first benchmark script fetches the example sources and the second creates the compilation database. Use new paths for the JSON file and certificate directory. Both positive and negative verdicts require Lean.

The [base profile](../benchmarks/leveldb-1.23.json) provides no concurrency guarantees. The [protected profile](../benchmarks/leveldb-protected.json) adds a contract for a lock-protected owner. The test compares each call with an independent inventory, removes one effect contract, and reruns the full analysis. The cache stores Clang facts. Python rules run again on every invocation.

### Reading a version 1 contract

**Resources.** `resources` maps each fully qualified class name to the names of its zero-argument `acquire` and `release` methods and a list of `use` methods. Acquisition increments the count by one. The final release destroys the object. The `initial` count describes creation only. It cannot establish the count on entry to an arbitrary function. The profile supplies the protocol explicitly, without inferring it from method bodies.

**Fields and callbacks.** `shared_fields` identifies owning `T*` fields for the graph. The `callbacks` and `unlock` lists identify registration and unlocking sites. Calls that pass a function and a state object contribute possible relationships to `payload_links`. Matching a constructor argument to a cleanup field proves neither instance identity nor callback execution. The `possible_unlock_chain` check uses reachability in the direct call graph and does not establish path feasibility.

**Isolated functions.** For a closed free function with one `T*` parameter and up to six `bool` parameters, an entry might look like this.

```json
{"entries":{"inspect":{"resource":"Box","holds":1,"effects":"isolated_count_only"}}}
```

The object must be non-null, and the exact number of incoming references must be zero or one. The model assumes no external changes, exceptions, observations of the count, or side effects from changing the count except destruction on the final release. With zero incoming references, counting starts at the first acquisition. The analyzer excludes removing the first reference as a means of controlling object creation.

Supported cases include direct aliases, branches on flags, early returns, and substitution of simple free `void` helpers taking the same pointer. References to one object are interchangeable and matched in reverse order. If a release site participates in different substitutions on different paths, Lifegraph withholds the recommendation. See the [ownership tests](../tests/ownership.py).

**Protected owners.** The `protected` model assumes that the named guard holds the lock from construction until scope exit. The named container's getter returns an object retained by that container. Every competing change of owner uses the same mutex.

Operations listed in `preserves`, including nested calls and cleanup, must complete normally, preserve the protection and owner, keep the reference private, and leave the count unobserved. These assumptions apply to every overload of the named helpers. `Ref` and `Unref` affect only the count and provide no additional synchronization. The model assumes normal API use and rules out hidden writes through aliases and other unmodeled effects. See the [LevelDB contract](../benchmarks/leveldb-protected.json).

Within one method, the rule looks for a guard on a field of `this`, a local pointer obtained from a getter on another field of `this`, a direct acquisition, and a final release through the same variable. It collapses intervening operations that preserve the owner, including loops, into one abstract use. The analyzer takes the contracts as assumptions. A different mutex, an opaque call, or an unsupported construct yields `UNKNOWN`.

**Reading the result.** `ownership.sites` lists static sites of resolved calls in indexed bodies. A site may execute many times. `ownership.results` gives a verdict for each acquisition. `ownership.joint` checks the combined removal of proven candidates within one closed function. Combining results across functions requires a separate check.

[Holds.lean](../formal/Holds.lean) checks every supplied path for one resource, validates the operations, and verifies that liveness is preserved at every prefix. `PROVED` and `REFUTED` apply to those traces. The proof assumes complete C++ extraction, correct loop abstraction, and valid contracts. An `UNKNOWN` result identifies a gap.

### Standalone concurrency and shutdown models

```sh
python3 python/ownership_interleave.py benchmarks/ownership_interleave.json
python3 python/ownership_schedule.py benchmarks/iterator_schedule.json
bash benchmarks/leveldb_sizes.sh
```

Both JSON files specify explicit models. The first command enumerates interleavings of programs that run once, with named mutexes and generation transfers or replacements. Lean then checks the resource projections. The second command searches for an order of mandatory events while checking reachable states and deadlocks up to a limit. The models may omit behavior present in the C++ program.

The last command requires Linux. It builds baseline and experimental copies of LevelDB from a local archive, checks the contents, and runs six pairs of exploratory measurements. The original source tree stays unchanged.

## Explicit ownership contracts

```sh
./lifegraph examples/contracts.cpp --root app::Engine --shared-type app::Handle
./lifegraph examples/contracts.cpp --root app::Manual \
  --shared-field app::Manual::device --shared-field app::Worker::target
./lifegraph --project /path/to/build --shared-type boost::intrusive_ptr
```

Both flags are repeatable. For `--shared-type`, supply the fully qualified template name after resolving aliases, without angle brackets. The first template argument must be the object type. For manual reference counting, specify each owning `T*` field separately with `--shared-field`. Other pointers of the same type keep their usual classification.

Names must match exactly. Lifegraph does not inspect the implementation to validate these declarations, so a typo can silently match nothing. The JSON `contracts` section lists supplied contracts. Applied contracts appear as `mode: "shared"`. The built-in `shared_ptr` mode remains available for compatibility.

The graph, cycle detection, and recommendations rely on these assumptions. For manually managed ownership, the proposed order describes releases. Reordering declarations alone cannot reorder calls to `Unref`. Check where each reference is acquired, transferred, and released. These flags do not extend automatic C++ trace extraction for Lean and cannot be combined with `--flow`.

## Checking a model without C++

```sh
./lifegraph --trace examples/manual.trace --prove view
```

In `slots owner backup view`, only the first slot initially holds the single resource. Each path starts from that state. Use `path -` for one path or enumerate all combinations of up to six Boolean parameters, such as `path transfer=0` and `path transfer=1`. The limits are 64 slots and 128 events per path, including cleanup at exit.

* `copy view owner` gives `view` a share of the resource held by `owner`, replacing any previous contents of `view`.
* `clear owner` releases that reference. Releasing the last reference determines when the object is destroyed.
* `use view` accesses the object. Scope exit automatically clears the slots in reverse declaration order. For a manual protocol, use `clear` to record the actual releases explicitly.

Lean checks replacing the selected slot with a borrow on every supplied path. Add `--certificate build/manual.lean` to save a certificate. To see a counterexample, copy [the example](../examples/manual.trace) and remove the line `copy backup owner`. In the `transfer=1` branch, only `view` will remain after `clear owner`. The guarantee assumes that the supplied model captures the relevant behavior of the real program.
