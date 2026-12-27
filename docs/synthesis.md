# Ownership plan synthesis

Lifegraph is a static analyzer written in C++20 and Python 3.10+. It builds a graph of type relationships from a compilation database, proposes a field destruction order, and flags strong references for manual review. It leaves the source files unchanged.

## Project-wide plan synthesis

Run these commands from the repository root.

```sh
./build.sh
./lifegraph --project examples/architecture --synthesize \
  --json build/architecture.json --cert-dir build/architecture-proofs
./lifegraph --project examples/architecture --synthesize \
  --architecture-policy examples/architecture/anchors.json
./lifegraph --project examples/threads --synthesize --contracts examples/threads/contracts.json
python3 python/architecture.py examples/architecture-policy.json
```

`--synthesize` uses the full index for the selected build. The `--root` filter only affects the graph display. Operations with unknown effects retain their existing ownership. Lifegraph withholds the plan if the index is incomplete, there are no supported choices, the search exceeds its budget, or replay fails. Exit code 3 can also mean that no feasible plan exists or that Lifegraph could not prepare the requested patch.

### Interprocedural memory analysis in C++20

With `--synthesize`, the libclang scanner builds a structured intermediate representation (IR) for each supported function in `functions[USR].memory_ir`. The [C++ interpreter](../src/memory/interpreter.cpp) reads the merged index from standard input. Once you have a complete index, you can rerun the analysis directly without Python.

```sh
./build.sh
./lifegraph --project examples/infer --synthesize --json build/ir-example.json
build/memory-analysis <build/ir-example.json >build/ir-result.json
```

The first build downloads the nlohmann/json 3.11.3 header into `.deps` and verifies its SHA-256 digest. This requires `curl` and `sha256sum`. The project workflow still uses Python to launch the scanner, merge translation units, run the project-wide architecture solver, and prepare certificates.

* [memory_ir.cpp](../src/project/memory_ir.cpp) represents object creation, copies, moves, borrows through `get()`, resets, deallocation, accesses, direct calls, returns, and `if` statements. Variable IDs come from Clang declarations. Each call to the same factory gets a distinct object ID, even when two calls appear on the same line.
* The interpreter tracks separate states for each branch. Null checks refine the current path. For arbitrary scalar conditions it explores both branches, which may include unreachable combinations. `points_to` collects all observed non-null targets for each call context. `observations` records the outcome of each modeled access and the branches taken.
* In `architecture.memory_analysis.functions`, `LIVE` means all modeled accesses occurred within the object's lifetime. `INVALID` means every path contained an access outside that lifetime. `MAYBE` means only some paths did. Unknown effects or exhausted budgets yield `UNKNOWN`. Each entry point has a limit of 16 frames, 127 branch splits, and 4,096 steps. The IR may omit unsupported functions. The summary count includes partial analyses.
* `conditional` lists separate results for functions with pointer parameters, assuming each parameter points to a distinct live object on entry. The interpreter drops those assumptions when substituting actual arguments. `sinks` records local owners passed to methods of member objects, so the destination remains visible even when the analysis is incomplete. The effect of passing an owner to a custom container remains unknown.
* [optimizer.cpp](../src/memory/optimizer.cpp) solves a minimum hitting set problem for local `shared_ptr` copies within one entry point. At each modeled step, every live managed object must retain at least one owner. The same choice applies across all branches. If the search is still incomplete after 50,000 states, Lifegraph rejects all replacements. On success, the interpreter replays all proposed replacements together. It compares pointer targets, accesses, and the sets of live managed objects at operation boundaries in the root frame. See `copy_plan` for the result.

These recommendations require review. The analysis does not model observable reference counts, implicit destruction order of locals at function exit, arbitrary constructors or destructors, loops, exceptions, or concurrency. Check how calls to `get()` and `reset()` must change when the pointer type changes. This analysis produces no Lean certificate or patch. The architecture solver determines the overall status and exit code.

### Last use of a local owner

For a local `std::shared_ptr<T>` named `p` and a standard sequence container field with the same element type, Lifegraph checks whether `push_back(p)` could become `push_back(std::move(p))`. The object keeps shared ownership semantics. Moving the handle avoids a temporary extra owner after insertion.

The [C++ scanner](../src/project/owner_flow.cpp) identifies references by their Clang declaration. The [C++ checker](../src/memory/transfer.cpp) merges possible handle states where branches join. Insertion requires a local owner with no known escaping reference to the handle itself. Accessing that handle after insertion blocks the replacement. Reading the pointee through `->` before insertion is allowed, including in the visible body of a nonvirtual function with a single reference parameter. Untracked arguments, lambda captures, or repeated insertion of the same handle in a loop rule out the change. A handle declared inside the loop body has a separate lifetime on each iteration.

In the JSON output, `architecture.memory_analysis.transfers` contains events, insertion sites, `REVIEW` suggestions, and reasons for `BLOCKED` decisions. The check focuses on a single variable and may produce a result even when the function as a whole is `UNKNOWN`. Review observable changes to `use_count()`, allocator effects, exceptions, and destruction timing. Lifegraph does not generate Lean certificates for these moves.

To compare the original and modified versions of Assimp 5.4.3 on BLEND, DXF, and 3MF inputs, use a new output directory outside the Assimp source tree.

```sh
bash benchmarks/assimp_moves_check.sh build/public/assimp-5.4.3 build/check-assimp-moves
```

The script builds both versions in a separate copy. It compares owner counts immediately after each insertion, import outcomes, scene counts, and selected geometry data. This checks the specific replacements on the test inputs. It does not measure runtime.

### Reading the plan

* `architecture.problem` contains nodes, mandatory precedence constraints, and groups of mutually exclusive choices. Each declaration's Clang Unified Symbol Resolution (USR) identifier maps to one choice across all observed uses. `architecture.evidence` links choices to initialization sites and accesses from destructors. The binding assumes stable instance identity on every path. A type name alone cannot establish identity.
* A borrower must finish before the owning field resets. A strong reference can keep the object alive beyond that reset. Additional `end:` nodes bound the lifetime from above, accounting for known chains of retained references. Storing an object by value requires compatible borrows. Review unknown external references, polymorphism, moves and copies of the root, and changes to addresses, constructors, or the ABI. The model checks destruction order. Initialization equivalence remains unproved.
* When contracts are available, the solver includes checked local holds. It rechecks simultaneous changes at multiple sites against trace prefixes. As a conservative measure, it avoids changing contexts connected by calls at the same time. For a pair of threads, a shared decision at an acquisition site must hold for every known launch involving that site. The `omit_in_launches` choice applies only to the launches examined.
* `architecture.solution` contains the cost, selected alternatives, and order. `orders` gives the field destruction order. `changed_orders` shows how it differs from the current order. Reverse the destruction order to get declaration order. The topological sort breaks ties in favor of the existing order, without minimizing the number of moves. The `[CYCLE · assuming all edges are borrows]` diagnostic concerns the original hypothesis of borrowing every link simultaneously.
* `architecture.alternatives` reports what happens when the solver forces a locally cheaper choice and reoptimizes the remaining decisions. It checks up to 32 alternatives with a combined budget of 20,000 states. This diagnostic search produces no separate certificates. `blocked` lists known coverage limits. An empty list does not establish full C++ coverage.
* With default weights, each eligible shared reference declaration left unchanged, separate storage allocation retained, or additional hold kept costs one unit. Blocked operations contribute nothing to the cost. Cost differences do not quantify bytes or time saved. Use consistent units when assigning weights to additional resources.

### Example across three translation units

In [examples/architecture](../examples/architecture), `Recording` and `Monitoring` use the same declarations of `Camera::encoder`, `Preview::encoder`, and `Encoder::sink`. The initializer for `sink` depends on `camera` in one class and on `preview` in the other. Borrowing all three references introduces cycles. The plan retains `Encoder::sink`, allows two borrows, and stores both root `encoder` objects by value. The model cost drops from 7 to 3. The [anchors.json](../examples/architecture/anchors.json) example also asks whether `camera` can own `scratch`. That transfer conflicts with the lifetime constraints. The example introduces `scratch` manually as an additional hypothesis.

### Inferring owners and regions

A compilation database is enough for the following two cases. Use `--architecture-policy` to supply additional constraints.

```sh
./lifegraph --project examples/promotion --synthesize --json build/promotion.json
./lifegraph --project examples/infer --synthesize --json build/infer.json --cert-dir build/infer-proofs
```

**Common owner.** The [Session constructor](../examples/promotion/promote.cpp) creates an `Image` in `decoder.image`, then copies the reference to `display.image`. The `transfer_to_root` alternative gives `Session` sole ownership and lets both components borrow the image. Declare the owner before both components so it is destroyed after them. This reduces the number of owning fields from two to one while preserving the number of `Image` instances.

`architecture.inferred_owners` records the recipients, source, and assignment sites. The scanner supports a single known parameterless constructor with assignments between fields of components stored by value. The chain starts with `std::make_shared<T>()`. Reassignment, other storage sites for the same component type, and detected reference escapes can rule out a transfer. For example, `return image.get()` blocks the transfer. Escape checks also apply when borrowing from existing fields. These checks are incomplete. Before editing the code, review all instances, root moves and copies, constructors, the ABI, and observable effects of destruction timing.

**Local object placement.** In [pipeline.cpp](../examples/infer/pipeline.cpp), Lifegraph recovers objects, aliases, calls, accesses, and releases. It expands direct calls across files using Clang declaration IDs. For objects released locally, the solver compares separate blocks, a single function region, and placement in the block of another object whose lifetime encloses theirs. The cost is the number of blocks. The solver computes offsets after choosing a strategy, so the byte count may exceed the minimum.

| Function | Observation | Result |
| --- | --- | --- |
| `sequential` | `decode` is released before `upload` is created | Both use offset 0 in an 8-byte region |
| `nested` | The lifetime of `tile` falls within that of `frame` | One 16-byte block with distinct offsets |
| `transferred` | `consume` deletes the object through a parameter | The release site is known and the object is excluded from the local region |
| `external` | The body of `publish` is unavailable | `UNKNOWN` for this function |

`architecture.inferred_storage` contains traces and reasons for rejection. `architecture.placement_checks` gives intervals, offsets, and alignments. [Lean](../formal/Placement.lean) checks lifetime bounds, accesses, capacity, alignment, and that objects live at the same time occupy disjoint memory ranges within a block. Distinct blocks are assumed disjoint. The proof covers the supplied model rows. It excludes fact extraction from C++, trace completeness, and correctness of any future edit. Lifegraph does not generate a patch for these transformations.

The supported subset covers straight-line free functions returning `void`, a parameterless entry point, simple POD types with scalar fields, single-object `new` and `delete`, local pointer copies, and assignments of integer literals to `int` fields. The model assumes normal completion. Exceptions and allocator effects require separate review. Lifegraph skips unsupported bodies that lack summaries and rejects any trace that calls one. Recursion, allocation inside a callee, or exhausted budgets also stop inference for the trace. Limits are 24 caller levels, 256 function entries, 1,024 events, and 32 objects per placement problem.

### Returning a buffer and its consumer together

With `--synthesize`, a `[REVIEW]` diagnostic can suggest replacing shared ownership with sole ownership. In Assimp 5.4.3, `BlenderImporter::ParseMagicToken` creates a vector, passes `uncompressed->data()` to a stream constructor, and returns both objects in separate fields of a struct. In `InternReadFile`, the stream moves via `std::move` while the buffer owner stays in the returned struct. Changing `input` to `unique_ptr` requires switching the factory to `make_unique` and moving the owning pointer on return. A raw pointer alone cannot keep the buffer alive after the function exits.

The scanner recognizes a local `std::make_shared<std::vector<…>>`, passing the address to another `make_shared`, and positional initialization of the returned struct. Branches with an empty field are allowed. An explicit copy of the owner or result, additional access to the owning field, or unknown use of the result can block the recommendation. `architecture.buffer_reviews` records creation, borrow, return, and call sites, along with constraints. A `BLOCKED` entry includes the reason for rejection.

#### Lifetime after a move

With a complete index, `--synthesize` connects the local variable receiving `std::move(result.field)` to direct call parameters. Each call through an intermediate function remaps parameter positions. A store into a field of an output parameter passed by reference creates a dependency on the specific object in the caller. The model assumes that a recipient constructed via `make_shared` may retain its argument until destruction. A missing definition, untracked use of the moved pointer, or recursion blocks this choice. Each context allows up to 20 nested calls and 128 substitutions.

`architecture.buffer_reviews[].contexts` contains call traces. The corresponding `orders` entries show the original and proposed **declaration order**. Each pair in `conflicting_destructions` gives a required destruction order, earlier object first, that the original order violates under the stated assumptions. This diagnostic alone does not establish a bug in the current code.

`architecture.buffer_plan` combines the observed contexts into a separate problem. Each field gets one choice across all call sites. The cost equals the number of deferred replacements. Initializer dependencies between local objects in the outer block are mandatory. For a selected replacement, the consumer, moved handle, and known recipients must all finish before the owner. With `--cert-dir DIR`, Lean checks the feasibility and cost of the selected order in `DIR/buffers/architecture.lean`. The certificate excludes search optimality and C++ semantics. The overall plan can return `UNKNOWN` and exit code 3 even when Lean has verified a conditional buffer order.

The Assimp 5.4.3 example follows the stream from `InternReadFile` through `ParseBlendFile(file, std::move(stream))` to `file.reader`. The proposed field order is `input, stream, error`. The proposed local order is `streamOrError, file, stream, scene`. When reordering fields, update the arguments in every positional return as well. The model cannot rule out further copies of the recipient, late access through other aliases, constructor or destructor effects, or exceptions. Review ABI changes and the actual lifetime of the borrowed address. Lifegraph leaves the source unchanged.

To compare the original implementation with the manually modified version in a separate copy, supply a new directory outside the source tree as the second argument.

```sh
bash benchmarks/assimp_blender_check.sh build/public/assimp-5.4.3 build/blender-check
```

The script builds the library with the BLEND importer and compares import outcomes, scene counts, coordinates, normals, face indices, and material indices. Both versions produced the same 25 successful imports and one error on the 26 bundled files. All four gzip files loaded successfully. The check covers selected scene data and does not measure runtime.

To repeat the analysis on local builds, configure Assimp 5.4.3 with tests disabled and bundled zlib, and Abseil 20240722.0 with C++17. Export a CMake compilation database for each build, then run

```sh
python3 benchmarks/large_projects.py build/public/project-assimp build/public/project-abseil --jobs 8
```

### Additional constraints on transfers and regions

[examples/architecture-policy.json](../examples/architecture-policy.json) lists objects, destruction order, resources, clients, eligible owners, and regions. For each transfer, the architecture solver requires the client to finish before the owner. Opening a region incurs a one-time cost. In this example, transferring each resource individually costs 5 units. Sharing a region costs 7 + 1 + 1 = 9 units, compared with 10 for two separate transfers and 12 for the original storage. The model explicitly assumes that resources exist at first access, the chosen deletion time is acceptable, and capacity and alignment are sufficient.

For a project, wrap the model in an object with `model` and `anchors` keys. Each anchor maps an object name from `model` to a fully qualified C++ field name. Each field accepts one anchor. The additional constraints participate in the same topological sort.

### Proof scope and patch generation

The solver partitions the combined graph of alternatives into strongly connected components, links dependent groups, and prunes the search using a lower bound on cost. The main search has a budget of 100,000 states. A completed search finds the minimum within the finite set of proposed alternatives. Lean independently checks the permutation, mandatory and selected precedence constraints, compatibility of choices, and total cost. The theorem excludes optimality, accuracy of C++ extraction, absence of unknown clients, and preservation of arbitrary program behavior.

```sh
./lifegraph --project build/public/project-leveldb --contracts benchmarks/leveldb-protected.json \
  --synthesize --json build/global-plan.json --cert-dir build/global-certificates \
  --review-diff build/holds.diff
git apply --check build/holds.diff
```

Choose new output paths. Patch generation covers only local `remove` choices from verified `isolated` and `protected` modes. Lifegraph rechecks all such edits together and writes a single diff. If any edit fails verification, it produces no diff. Run from a directory containing the source files to edit. Lifegraph checks SHA-256 digests of the affected files and assumes the headers, build configuration, and original contracts are still current. Storage by value, transfers into regions, field borrows, and launch-specific thread decisions remain suggestions and are excluded from the diff.
