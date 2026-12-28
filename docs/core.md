# The typed ownership core

The experimental `--core` mode uses one C++ representation for object identity, access checks, owner selection and arena layout. The existing scanner remains available for field order, shutdown planning, threading contracts and other features still being migrated. A result from either mode applies only to its own model.

## Run it

Build with matching LLVM and Clang development packages, including the Clang C++ Tooling headers, `libclang-cpp`, `libLLVM` and the existing libclang C dependencies. Development and tests used 22.1.8 on Linux.

```sh
LIFEGRAPH_CORE=ON ./build.sh
./lifegraph --core --project examples/core
./lifegraph --core examples/core/client.cpp --with-tu examples/core/library.cpp --root preview
./lifegraph --core --project examples/core --json build/core.json --certificate build/owners.lean
```

The last command needs Lean 4.12.0 and new output paths. The wrapper defaults to `LIFEGRAPH_CORE=AUTO` and builds the LibTooling executable when dependencies are available. Use `ON` to fail on missing dependencies or `OFF` to omit the executable. For split installations, set `LLVM_CONFIG`, or point `CLANG_CPP_INCLUDE`, `LLVM_INCLUDE`, `LIBCLANG_CPP` and `LIBLLVM` at matching headers and shared libraries. Run `LIFEGRAPH_CORE=ON ./test.sh` for the integrated tests.

A project uses the C++ translation units in a compilation database. C sources are listed in `skipped`. Conflicting commands, parse failures and conflicting definitions stop the run. Use `-p BUILD` for selected sources. With `--core`, an optional `--root` selects one unambiguous qualified **function**. Otherwise each extracted definition is a separate entry point. The caller must supply a trusted checkout and compiler arguments.

## Follow one decision

In [client.cpp](../examples/core/client.cpp), `preview` gets a new shared owner from `create` and copies it into `view`. The interpreter enters [draw](../examples/core/library.cpp) with a raw alias of the same allocation. Both handles are live during the access. The automatic destruction of `view` precedes that of `owner`. Replacing the copy with a borrow leaves the final release at the same program point.

In `keep`, the original owner resets before the access. Only `last` can retain the object. Its site therefore forms a singleton requirement. In `branch`, the interpreter visits both successors and records a failing access on the path through `reset`. That entry is excluded from successful replay.

## Data flow

1. [Lowering](../src/core/frontend.cpp) processes a translation unit using Clang's AST and CFG with automatic destructors and lifetime ends. [The IR](../include/lifegraph/core/ir.hpp) stores operations, source coordinates, local slot identities, typed parameters and successor block IDs. It holds no AST pointers. [Linking](../src/core/link.cpp) validates references, merges equal definitions by Clang USR and distinguishes internal linkage across translation units.
2. [Execution](../src/core/execution.cpp) explores branches separately, passing object identities into callee frames. A raw alias holds an identity without extending its lifetime. Shared and unique handles hold an object live. A manual allocation stays live until deletion. Access checks, exit checks and owner constraints see the same state. The exported points-to map is a union over paths, while the interpreter keeps individual states.
3. [Eligibility](../src/core/analysis.cpp) limits edits to named local shared copies with a single acquisition. Uses that require an owning API, another copy, a move or a return pin the corresponding slot. A site has the same decision across paths and invocations. Each live object with no fixed owner contributes a set of candidate sites. The plan must keep at least one site in every such set. Sites reached during an incomplete or failing entry are pinned if they also participate in completed entries.
4. [Selection](../src/core/selection.cpp) minimizes the number of retained sites, using connected components and branch-and-bound on a finite hitting-set problem. This cost ignores dynamic execution frequency. A separate checker validates the partition and each original requirement. Execution then repeats with all selected borrows together. A changed access, live-object set at an instruction boundary, reached site set or path count rejects the proposal.
5. [Placement](../src/core/placement.cpp) considers up to 256 direct, acyclic, trivial, scalar-form heap allocations per completed entry without a raw return. Whenever an allocation starts, all still-live eligible allocations conflict with it. An aligned first-fit layout may overlap byte ranges only for nonconflicting pairs. A second check validates bounds, alignment, arithmetic and conflict separation. The base must satisfy the maximum required alignment. The baseline uses the same site order without reuse. This compares modeled layouts and does not measure process memory or prove that replacing the allocator is safe.
6. With `--certificate`, [Lean](../formal/Owners.lean) checks that kept and borrowed IDs partition the exported candidate set and that retained IDs hit every requirement. The certificate uses indices in sorted site-key order. This theorem does not establish optimality, correct C++ extraction, completeness of the requirements, arena safety or observational equivalence of a source rewrite.

## Reading the result

The JSON schema `lifegraph.core.v1` contains the linked `ir`, entry `functions`, a scoped `plan` and optional Lean `coverage`. Inspect the per-entry observations, paths, assumptions and exclusions before considering an edit. A checked plan can coexist with failing and unsupported entries. No input file is edited.

| Entry status | Meaning in the finite model |
| --- | --- |
| LIVE | All explored paths completed without a modeled violation |
| CONDITIONAL | Successful under distinct, non-null handle inputs and externally live raw pointees |
| INVALID | Every explored path failed a modeled check |
| MAYBE | Both failing and successful paths occurred |
| UNKNOWN | Unsupported effect or budget limit prevented a conclusion |

Pointer arguments use those input assumptions even when reporting a failure. Scalar conditions may take either branch independently. An infeasible path can therefore produce a warning. A missing definition, recursive call, unsupported effect, absence of a terminal state or exceeded budget yields `UNKNOWN`. Limits per entry are 16 active frames, 2,048 splits, 8,192 execution steps, 128 disjuncts per control point and separate budgets of 100,000 state and snapshot cells. The selection search has a separate 50,000-state limit.

The supported subset covers normal synchronous paths, direct calls, selected scalar operations, trivial allocations, local aliases and selected shared and unique handle operations. `--shared-type ns::Handle` explicitly contracts a template to obey the modeled shared-handle semantics for copy, move, empty construction, reset, truth tests, get and dereference. The analyzer does not validate the implementation or infer a protocol from arbitrary method names. It assumes ordinary allocation and release semantics without observable custom deleters or reference count inspection.

Templates, implicit functions and lambda bodies are outside the definition inventory. Constructors, destructors, virtual dispatch, general field effects, opaque calls, synchronization, exceptional paths and arbitrary escapes lack complete models. The reported counts cover extracted entries, not all executable behavior. Neither a successful exit nor a checked finite plan warrants an automatic C++ rewrite.

## Memory domain and convergence

[The domain](../include/lifegraph/core/domain.hpp) maps each control point to a bounded set of possible memory states. A control point contains the full stack of function IDs, block positions, next instructions and return destinations. Each memory state holds slot bindings, candidate tags, pending return values, manual allocations and externally live inputs.

* **Projection.** [Backward liveness](../src/core/liveness.cpp) propagates reads to predecessors until no new facts appear. At the active block entry we drop raw bindings whose incoming value cannot be read before a write. An owner remains relevant until release even if nobody will read it again. Suspended callers keep their bindings. An orphaned manual allocation remains an obligation.
* **Identity.** Each new allocation receives a fresh generation at its IR site. The execution witness keeps concrete generation names. [Canonicalization](../src/core/domain.cpp) numbers the generations still present in the key by first occurrence, independently per site. It traverses slots in declaration-ID order and includes all manual and external roots. A stale alias cannot become a pointer to a fresh object merely because both came from the same instruction. Fixed inputs and acyclic arena sites reserve generation zero.
* **Join.** The order is inclusion of canonical alternatives with an additional greatest element, top. Bottom is the empty set. Join is set union up to 128 distinct alternatives. The next distinct state forces top and the entry returns `UNKNOWN`. Separate branches retaining only A and only B generate two mandatory singleton requirements. A union of the owners into one requirement would incorrectly permit removing either one.
* **Convergence.** The worklist expands one representative per new canonical alternative. Loops allocating and releasing fresh objects can stabilize once only generation names differ. A static arena offset does not model overlapping loop iterations, so cyclic allocation sites are excluded from placement. Unbounded outstanding allocations can still exhaust the domain. Reachability says nothing about termination.

The JSON fields `states`, `merged` and `paths` count admitted block-entry states, covered arrivals and representative terminal outcomes. `max_alternatives` records the largest finite disjunction and `forgotten` counts raw bindings dropped across arrivals. These are analysis counters, not concrete execution counts. The points-to and observation outputs describe representatives. A complete run checks the modeled effects, not every possible allocation serial number.

[Domain.lean](../formal/Domain.lean) proves coverage, monotonicity and leastness of bounded join, preservation of live objects by injective renaming and owner coverage, and the backward liveness criterion for dropping an incoming raw value. The reachability theorem assumes matching successors for equivalent keys and a closed set of representatives. It does not prove that the implementation satisfies these hypotheses. Tests cover generation permutations, destructive updates, cross-frame aliases, finite joins, overflow and comparison with an independent forward read-before-write oracle.

See [Van Horn and Might, sections 2.5 and 4](https://arxiv.org/abs/1105.1743) for abstract addresses and garbage collection, and [Clang's dataflow introduction](https://clang.llvm.org/docs/DataFlowAnalysisIntro.html) for fixed-point iteration. This implementation uses a site-preserving quotient and bounded disjunctions. It does not compute a minimal automaton or prove soundness of Clang lowering.

## Ownership and logical reachability

In [Herb Sutter's graph example at 45:28](https://www.youtube.com/watch?v=JfmTagWcqoE&t=2728s), a container owns nodes while application links describe paths through the graph. Removing the last path from an application root can leave a node alive in the container. Whether retaining it is intentional depends on the application's reclamation policy. [The discussion at 1:02:57](https://www.youtube.com/watch?v=JfmTagWcqoE&t=3777s) explains why local reference counts alone cannot determine group reachability.

The core checks modeled lifetime obligations. Its backward liveness analysis determines whether a slot may be read before its next write. It does not infer application roots, identify excess retention in arbitrary containers, or determine when an allocator returns storage.

### Graph analysis

Run `./lifegraph --core examples/retention.cpp --json build/retention.json` with a fresh output path. The graph section covers all submitted translation units, even with a CFG entry selected by `--root`. The two analyses share a Clang parse and have different coverage. A graph review can accompany an UNKNOWN function. It never authorizes a CFG edit or a Lean certificate.

* **Extraction.** [Record fields](../src/core/fields.cpp) and [object snapshots](../src/core/snapshot.cpp) produce [plain C++ values](../include/lifegraph/graph/model.hpp). Clang objects stay inside the translation unit. Identical records merge by declaration ID. Conflicting definitions appear in `excluded_types` or `excluded_snapshots`.
* **Type topology.** [Iterative Kosaraju](../src/graph/analysis.cpp) finds cyclic strongly connected components over all links and again over modeled ownership. By-value members and unique handles count as exclusive ownership. A raw pointer or reference adds a possible access path. Unmodeled manual ownership, custom deleters and aliases can invalidate these assumptions. Recursive types can form acyclic object graphs. Two or more direct shared fields of the same enclosing type appear in `repeated_shared_links` for review, including benign trees.
* **Instances.** The current extractor takes a snapshot just before local cleanup for simple straight-line, parameterless free functions returning void. It supports zero-argument `make_shared` of arithmetic types and simple aggregates, local copies, direct field stores, `get`, `reset`, weak observers and local vectors of shared pointers with `push_back` and `clear`. Object names identify allocating locals. Branches, unmodeled calls, captures, aliasing constructors and other unsupported effects skip the snapshot. An empty snapshot list gives no evidence about object retention.
* **Roots.** By default local handles and local vector elements supply possible application roots. Mark one or more local handles with `[[clang::annotate("lifegraph.root")]]` to replace this default. Ownership stays unchanged. Logical traversal follows all modeled links between live nodes, including weak links that could be locked. In `detached`, removing the application link leaves `saved` alive solely through the pool.
* **Lifetime.** Repeatedly remove nodes without external owners or incoming strong edges from remaining nodes. The stable set is `alive`. Subtracting logical reachability gives `retained`. Repeating with no external owners gives `survivors`, including descendants of cycles. [Reachability.lean](../formal/Reachability.lean) proves that a stable result of these deletion steps is greatest and that strongly reachable nodes and cycles survive pruning. This assumes a fixed graph and excludes destructor effects, concurrency and resurrection.
* **Storage.** An expired target with a surviving weak observer is recorded in `expired_weak`. For `make_shared`, `possible_storage_retention` flags a potential coallocated block. Actual allocation layout, destruction completion on another thread, allocator behavior and retained bytes are outside the model.
* **Review.** [Proposal search](../src/graph/rewrite.cpp) groups shared edges by field declaration within one snapshot. It minimizes the number of weakened cycle fields while preserving the pre-exit live set and leaving no survivors after local release. If necessary it tries keeping the survivors under a common external owner until cleanup. Search stops above 12 candidate fields or 100,000 estimated object and edge visits. The checks cover two endpoints only. They do not validate intermediate uses, other functions, callback cancellation, destructor ordering or observable weak-lock failure. Review proposals separately.

### Reproducing the Assimp link check

With Assimp 5.4.3 configured under the benchmark directories, run the following from the project root.

```sh
./lifegraph --core --project build/public/project-assimp
clang++ -std=c++20 -Ibuild/public/project-assimp/include \
  -Ibuild/public/assimp-5.4.3/code -Ibuild/public/assimp-5.4.3/include \
  benchmarks/assimp_links.cpp -o build/assimp-links
build/assimp-links
```

[The independent check](../benchmarks/assimp_links.cpp) constructs reciprocal links in two actual Blender importer types and a control with a raw back link. It measures the remaining strong counts via weak observers after releasing local owners, then breaks the cycle and verifies expiration. It does not import a file or establish that a specific scene creates these links.
