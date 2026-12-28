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

A project uses the C++ translation units in a compilation database. C sources are listed in `skipped`. Conflicting commands, parse failures and conflicting definitions at distinct source locations stop the run. When different translation units produce incompatible function bodies at the same header location, linking replaces that definition with an unknown effect. Inspect `conflicting_functions` and type conflicts in `graph.excluded_types`. Use `-p BUILD` for selected sources. With `--core`, an optional `--root` selects one unambiguous qualified **function**. Otherwise each extracted definition is a separate entry point. The `entry_scope` field records the selected root, selected entry count and linked definition count. A change to a callee might only be valid for the selected caller. Reanalyze all clients before editing a shared definition. The caller must supply a trusted checkout and compiler arguments.

## Follow one decision

In [client.cpp](../examples/core/client.cpp), `preview` gets a new shared owner from `create` and copies it into `view`. The interpreter enters [draw](../examples/core/library.cpp) with a raw alias of the same allocation. Both handles are live during the access. The automatic destruction of `view` precedes that of `owner`. Replacing the copy with a borrow leaves the final release at the same program point.

In `keep`, the original owner resets before the access. Only `last` can retain the object. Its site therefore forms a singleton requirement. In `branch`, the interpreter visits both successors and records a failing access on the path through `reset`. That entry is excluded from successful replay.

## Data flow

1. [The front end](../src/core/frontend.cpp) processes one translation unit at a time. [Lowering](../src/core/lower_control.cpp) uses Clang's AST and CFG with initializers, automatic destructors and lifetime ends. Lexical declaration order fixes local slot identities even when a change removes a destructor. [The IR](../include/lifegraph/core/ir.hpp) stores operations, source coordinates, local slot identities, typed parameters and successor block IDs. It holds no AST pointers. [Linking](../src/core/link.cpp) validates references, merges equal definitions by Clang USR and distinguishes internal linkage across translation units.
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

For an `UNKNOWN` entry, `first_stop` records the first obstacle encountered in traversal order. Look up its `frames` in the linked IR to follow the call chain from the entry to the stopping frame. The `location` and `detail` fields identify the relevant source position and reason. A later path may encounter other obstacles.

| `first_stop.stage` | Where analysis stopped |
| --- | --- |
| `definition` | A whole function could not be lowered into the model |
| `operation` | A statement or expression introduced an unsupported effect |
| `link` | A required callee or destructor was missing or conflicted |
| `input` | The entry's parameter lifetime could not be initialized |
| `execution` | The interpreter could not establish the next state or reach a terminal state |
| `budget` | A bound on exploration or memory was reached |

`entry_coverage.statuses` counts the selected entries by result. `unknown_by_stage` assigns each incomplete entry to one stage. `unknown_in_callees` counts how many of those same entries stopped with multiple frames on the stack. A shared callee can block many entries. See the [whole-project checks](core_projects.md) for worked examples.

Pointer arguments use those input assumptions even when reporting a failure. Repeated tests of an immutable by-value Boolean parameter reuse the first choice, including negation and direct parameter forwarding. A literal Boolean at a direct call fixes that parameter. Assignments, reference binding, capture, taking the address or volatile access disable this refinement. Other scalar conditions may take either branch independently. An infeasible path can therefore produce a warning. Short-circuit guards preserve conditional evaluation of the right operand. See [guard tests](../tests/short_circuit.py) and [predicate tests](../tests/predicates.py). A missing definition, unsupported effect, absence of a terminal state or exceeded budget yields `UNKNOWN`. Recursive and nonrecursive calls share the same stack budget. Limits per entry are 16 active frames, 2,048 splits, 8,192 execution steps, 128 disjuncts per control point and separate budgets of 100,000 state and snapshot cells. The selection search has a separate 50,000-state limit.

The supported subset covers normal synchronous paths, direct calls, local aliases, manual allocations and selected shared and unique handle operations. Array and scalar delete must match the allocation form. The heap model distinguishes separate storage and possible coallocation. Some constructors, single nonvirtual bases, destructor bodies, automatic field cleanup and final releases through a shared or unique owner are modeled. Weak promotion fails while the object is being destroyed. Unsupported or ambiguous cleanup can make an entry `UNKNOWN`. See [synthetic construction and destruction](lifecycle.md), [standard value types and guard lifetimes](standard_types.md) and [release order](release_order.md). `--shared-type ns::Handle` explicitly contracts a template to obey the modeled shared-handle semantics for copy, move, empty construction, reset, truth tests, get and dereference. The analyzer does not validate the implementation or infer a protocol from arbitrary method names. It assumes ordinary allocation and release semantics without observable custom deleters or reference count inspection.

Templates, implicit functions and lambda bodies are outside the definition inventory. General construction, user-defined destruction, virtual dispatch, arbitrary field effects, opaque calls, synchronization, exceptional paths and arbitrary escapes lack complete models. The reported counts cover extracted entries, not all executable behavior. Neither a successful exit nor a checked finite plan warrants an automatic C++ rewrite.

## Memory domain and convergence

[The domain](../include/lifegraph/core/domain.hpp) maps each control point to a bounded set of possible memory states. A control point contains the full stack of function IDs, block positions, next instructions and return destinations. Each memory state holds slot bindings, candidate tags, pending return values, manual allocations, externally live inputs and fields indexed by object identity and declaration. Control identities and designated addresses are tracked separately.

* **Control equivalence.** [Partition refinement](../src/core/liveness.cpp) groups instruction-free blocks by condition and ordered successor classes until stable. Every instruction-bearing block keeps its own identity, including allocation sites. Functions with over 512 blocks retain all original IDs. Execution follows the original edges and uses representatives only in the visited-state key. `merged_blocks` counts redundant control points in functions entered during a run. [Tests](../tests/liveness.cpp) compare against synchronized pair exploration on 5,832 labeled graphs.
* **Projection.** [Backward liveness](../src/core/liveness.cpp) propagates reads to predecessors until no new facts appear. At the active block entry we drop raw bindings whose incoming value cannot be read before a write. An owner remains relevant until release even if nobody will read it again. Suspended callers keep their bindings. An orphaned manual allocation remains an obligation.
* **Identity.** Each new allocation receives a fresh generation at its IR site. The execution witness keeps concrete generation names. [Canonicalization](../src/core/domain.cpp) numbers the generations still present in the key by first occurrence, independently per site. It traverses slots in declaration-ID order and includes all manual and external roots. A stale alias cannot become a pointer to a fresh object merely because both came from the same instruction. Fixed inputs and acyclic arena sites reserve generation zero.
* **Join.** The order is inclusion of canonical alternatives with an additional greatest element, top. Bottom is the empty set. Join is set union up to 128 distinct alternatives. The next distinct state forces top and the entry returns `UNKNOWN`. Separate branches retaining only A and only B generate two mandatory singleton requirements. A union of the owners into one requirement would incorrectly permit removing either one.
* **Convergence.** The worklist expands one representative per new canonical alternative. Loops allocating and releasing fresh objects can stabilize once only generation names differ. A static arena offset does not model overlapping loop iterations, so cyclic allocation sites are excluded from placement. Unbounded outstanding allocations can still exhaust the domain. Reachability says nothing about termination.

The JSON fields `states`, `merged` and `paths` count admitted block-entry states, covered arrivals and representative terminal outcomes. `refined_branches` counts Boolean tests decided by existing predicate facts. [A Lean theorem and executable test](control.md) check the control partition separately from heap equivalence. `max_alternatives` records the largest finite disjunction and `forgotten` counts raw bindings dropped across arrivals. These are analysis counters, not concrete execution counts. The points-to and observation outputs describe representatives. A complete run checks the modeled effects, not every possible allocation serial number.

[Domain.lean](../formal/Domain.lean) proves coverage, monotonicity and leastness of bounded join, preservation of live objects by injective renaming and owner coverage, and the backward liveness criterion for dropping an incoming raw value. The reachability theorem assumes matching successors for equivalent keys and a closed set of representatives. It does not prove that the implementation satisfies these hypotheses. Tests cover generation permutations, destructive updates, cross-frame aliases, finite joins, overflow and comparison with an independent forward read-before-write oracle.

See [Van Horn and Might, sections 2.5 and 4](https://arxiv.org/abs/1105.1743) for abstract addresses and garbage collection, and [Clang's dataflow introduction](https://clang.llvm.org/docs/DataFlowAnalysisIntro.html) for fixed-point iteration. This implementation uses a site-preserving quotient and bounded disjunctions. It does not compute a minimal automaton or prove soundness of Clang lowering.

## Heap effects and field decisions

The interpreter passes object identities across direct calls, including supported nonvirtual method calls through the receiver. It tracks selected aggregate initializations, field reads and writes, unique moves, weak promotion, and local vectors of shared handles with push, pop, clear, back, front, constant-index reads and selected replacements. A local copy loaded from a modeled field or vector can participate in the same owner-selection search as a direct local copy. [Regression cases](../tests/container_owners.py) distinguish a stable element from an owner that will be popped or replaced. A shared cycle can survive a successful access check. Inspect `heap_outcomes` for representative post-cleanup graphs on paths that touched the heap. Partial entries can have observations from earlier paths.

For supported pointer fields of incoming objects, the first load explores null and a fresh distinct live target. Repeated reads reuse that choice for the same object and field. Raw input targets are assumed externally live. Inspect `input_fields` for these assumptions. On a mixed result, `nonnull_suffices` lists a joint sufficient condition if replay with those non-null fields succeeds. It need not be minimal. [Constructor evidence](../src/core/constructors.cpp) lists observed initializers or assignments. It cannot establish an invariant across all constructors, subsequent writes, moves and destruction. The original warning remains visible.

[Field replay](../src/core/field_plan.cpp) evaluates two independent alternatives.

* `borrow_plan` maximizes the number of shared field declarations made non-owning. A nonempty replacement must point to a live target at every modeled checkpoint while stored and cannot survive the entry. Reads requiring ownership can block the change.
* `field_plan` minimizes the number of shared cycle fields weakened, modeling a lock on read. Replay must eliminate modeled survivors after cleanup.

Fields used by one completed entry are connected. Search considers up to 12 candidates and 100,000 estimated baseline steps per component, then checks the union again. Replay compares representative path counts, observations, points-to and control sets, accessed fields, returns and live sets before final automatic cleanup. Inspect `entries`, `excluded`, `unresolved` and per-field `blocked` reasons. Exclusions cover known accesses only. Unsupported code can hide additional callers. Use [joint_plan](joint.md) to review a combination that passed simultaneous replay. Individual plans can disagree about which owner must remain. [External-owner witnesses](retention.md) show how retaining a source independently can leave a borrowed target expired. The local Lean certificate does not cover field policies.

## Other evidence in the same report

The following analyses can produce findings even when an entry's heap model is incomplete.

* [Manual ownership](manual.md), [field usage](field_audit.md), [parameter forwarding](parameters.md) and [local copies](copy_audit.md) use declaration identities and AST evidence. Their inventories span all parsed translation units. Review flags carry no lifetime guarantee.
* [Source replay](copy_audit.md#checking-the-edited-program) checks explicitly selected declarations after reparsing the combined changes. See the [Assimp material](assimp_material.md) and [DXF](assimp_dxf.md) experiments for edits that still depend on external assumptions.
* [Intrusive counts](count_cfg.md) require an explicit contract for operations and incoming holds. [Lean certificates](count_certificate.md) check every finite prefix of the projected graph under the declared assumptions. The checker uses no class-name heuristic to infer ownership. [The LevelDB RAII experiment](leveldb.md) covers a separate manual field.

## Ownership and logical reachability

In [Herb Sutter's graph example at 45:28](https://www.youtube.com/watch?v=JfmTagWcqoE&t=2728s), a container owns nodes while application links describe paths through the graph. Removing the last path from an application root can leave a node alive in the container. Whether retaining it is intentional depends on the application's reclamation policy. [The discussion at 1:02:57](https://www.youtube.com/watch?v=JfmTagWcqoE&t=3777s) explains why local reference counts alone cannot determine group reachability.

The core checks modeled lifetime obligations. Its backward liveness analysis determines whether a slot may be read before its next write. It does not infer application roots, identify excess retention in arbitrary containers, or determine when an allocator returns storage.

### Graph analysis

Run `./lifegraph --core examples/retention.cpp --json build/retention.json` with a fresh output path. Type topology covers all submitted translation units. Object snapshots follow the selected CFG entries. A type-level review can accompany an UNKNOWN function. It never authorizes a CFG edit or a Lean certificate.

* **Extraction.** [Record fields](../src/core/fields.cpp) and [object snapshots](../src/core/snapshot.cpp) produce [plain C++ values](../include/lifegraph/graph/model.hpp). Clang objects stay inside the translation unit. Identical records merge by declaration ID. Conflicting record definitions appear in `excluded_types`.
* **Type topology.** [Iterative Kosaraju](../src/graph/analysis.cpp) finds cyclic strongly connected components over all links and again over modeled ownership. By-value members and unique handles count as exclusive ownership. A raw pointer or reference adds a possible access path. Unmodeled manual ownership, custom deleters and aliases can invalidate these assumptions. Recursive types can form acyclic object graphs. Two or more direct shared fields of the same enclosing type appear in `repeated_shared_links` for review, including benign trees.
* **Instances.** [Snapshot projection](../src/core/snapshot.cpp) reads the same heap used for access checks. For completed LIVE or CONDITIONAL entries it reports representative states captured before the final sequence of automatic releases when local allocations were observed. One function may yield multiple snapshots. Empty results give no evidence about retention.
* **Roots.** By default local handles and local vector elements supply possible application roots. Mark one or more local handles with `[[clang::annotate("lifegraph.root")]]` to replace this default. Ownership stays unchanged. Logical traversal follows all modeled links between live nodes, including weak links that could be locked. In `detached`, removing the application link leaves `saved` alive solely through the pool.
* **Lifetime.** Repeatedly remove nodes without external owners or incoming strong edges from remaining nodes. The stable set is `alive`. Subtracting logical reachability gives `retained`. Repeating with no external owners gives `survivors`, including descendants of cycles. [Reachability.lean](../formal/Reachability.lean) proves that a stable result of these deletion steps is greatest and that strongly reachable nodes and cycles survive pruning. This assumes a fixed graph and excludes destructor effects, concurrency and resurrection.
* **Storage.** An expired target with a surviving weak observer is recorded in `expired_weak`. For `make_shared`, `possible_storage_retention` flags a potential coallocated block. Actual allocation layout, destruction completion on another thread, allocator behavior and retained bytes are outside the model.
* **Review.** [Proposal search](../src/graph/rewrite.cpp) groups shared edges by field declaration within one snapshot. It minimizes the number of weakened cycle fields while preserving the pre-exit live set and leaving no survivors after local release. If necessary it tries keeping the survivors under a common external owner until cleanup. Search stops above 12 candidate fields or 100,000 estimated object and edge visits. The checks cover two endpoints only. They do not validate intermediate uses, other functions, callback cancellation, destructor ordering or observable weak-lock failure. Review proposals separately.

### Reclamation and shutdown

[Reclamation](../src/graph/reclamation.cpp) reports the rounds of a batched release, maximum layer width, strong releases and residual nodes. A verified `parallel_layers` schedule assumes an external release barrier and queued destruction. For unreachable cycles, `deferred_group` requires a registry capable of pinning every listed member. Clear the listed shared edges while pinned, then release the pins. The checker compares the pinned live set and the final reachable and reclaimed objects. Review each snapshot's preconditions, especially hidden owners, concurrent accesses, resurrection and destructor dependencies. Width is a structural measure. Timing and actual thread safety require separate checks.

The [shutdown protocol checker](protocol.md) explores callback interleavings under explicit event contracts and can suggest ordering constraints. It accepts a JSON model or a restricted annotated C++ sequence. Its verdict is independent of ordinary CFG coverage.

### Reproducing the Assimp link check

With Assimp 5.4.3 configured under the benchmark directories, run the following from the project root.

```sh
./lifegraph --core --project build/public/project-assimp
clang++ -std=c++20 -Ibuild/public/project-assimp/include \
  -Ibuild/public/assimp-5.4.3/code -Ibuild/public/assimp-5.4.3/include \
  benchmarks/assimp_links.cpp -o build/assimp-links
build/assimp-links
bash benchmarks/assimp_fields.sh
bash benchmarks/assimp_links_import.sh
```

[The independent check](../benchmarks/assimp_links.cpp) constructs reciprocal links in two actual Blender importer types and a control with a raw back link. It measures the remaining strong counts via weak observers after releasing local owners, then breaks the cycle and verifies expiration. It does not import a file or establish that a specific scene creates these links.

[Field scenarios](../benchmarks/assimp_fields.cpp) instantiate the actual types and exercise both replay policies. The first script checks that both plans select `CollectionChild::prev` and `GroupObject::prev`, compiles isolated header variants and checks the remaining owner counts. These scenarios explicitly construct the links. The whole-project scan alone did not infer those runtime graphs.

The second script copies the source tree, instruments the conversion sites, builds three Blender importer variants and compares import summaries and the probe's mesh bytes. In the 5.4.3 run all three variants agreed on 25 successful imports and one failed import (`BlenderDefault_262.blend`). Only one CollectionChild conversion and no GroupObject conversions were observed per variant. Agreement therefore gives little coverage of reciprocal links. The script also runs a [three-node fixture through the real converter](assimp.md) and checks behavior when the tail has a separate owner.
