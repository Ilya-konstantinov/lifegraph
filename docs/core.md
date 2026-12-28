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
5. [Placement](../src/core/placement.cpp) considers up to 256 direct, trivial, scalar-form heap allocations per completed entry without a raw return. Whenever an allocation starts, all still-live eligible allocations conflict with it. An aligned first-fit layout may overlap byte ranges only for nonconflicting pairs. A second check validates bounds, alignment, arithmetic and conflict separation. The base must satisfy the maximum required alignment. The baseline uses the same site order without reuse. This compares modeled layouts and does not measure process memory or prove that replacing the allocator is safe.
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

Pointer arguments use those input assumptions even when reporting a failure. Scalar conditions may take either branch independently. An infeasible path can therefore produce a warning. A missing definition, recursive call, unsupported effect, repeated arena allocation site, absence of a terminal state or exceeded budget yields `UNKNOWN`. Limits per entry are 16 active frames, 127 splits, 8,192 execution steps 512 allocation events per path and separate budgets of 100,000 state and snapshot cells. The selection search has a separate 50,000-state limit.

The supported subset covers normal synchronous paths, direct calls, selected scalar operations, trivial allocations, local aliases and selected shared and unique handle operations. `--shared-type ns::Handle` explicitly contracts a template to obey the modeled shared-handle semantics for copy, move, empty construction, reset, truth tests, get and dereference. The analyzer does not validate the implementation or infer a protocol from arbitrary method names. It assumes ordinary allocation and release semantics without observable custom deleters or reference count inspection.

Templates, implicit functions and lambda bodies are outside the definition inventory. Constructors, destructors, virtual dispatch, general field effects, opaque calls, synchronization, exceptional paths and arbitrary escapes lack complete models. The reported counts cover extracted entries, not all executable behavior. Neither a successful exit nor a checked finite plan warrants an automatic C++ rewrite.

## State graph and convergence

Execution uses a worklist of branch alternatives and a set of previously discovered configurations. A key contains the full stack of instruction positions, slot values, candidate tags, return values and destinations, manual and external objects, allocation counter and visited arena sites. Two paths reaching the same key share the same future in this model. Diagnostics retain a representative path. The JSON fields `states`, `merged` and `paths` count distinct block-entry configurations, repeated configurations and representative terminal outcomes. They do not count concrete C++ executions.

A loop can stabilize when it revisits the same memory state. This establishes reachability within the model and says nothing about termination. Fresh allocation identities and unbounded contexts prevent unrestricted convergence. The core returns `UNKNOWN` when the supported domain or budgets are exceeded.

Merging states with different owners by union would lose correlations. If only A owns an object on one branch and only B owns it on another, the solver must receive both singleton requirements. A single requirement containing A and B would allow an invalid change. The `separate` regression in [tests/core.py](../tests/core.py) exercises this case.

The approach uses graph reachability over explicit machine states. See [Van Horn and Might, sections 2.5 and 4](https://arxiv.org/abs/1105.1743) for the distinction between concrete machines, bounded abstract addresses and abstract garbage collection, and [Clang's dataflow introduction](https://clang.llvm.org/docs/DataFlowAnalysisIntro.html) for fixed-point iteration. Lifegraph currently shares identical configurations. It does not implement a general abstract heap join, widening, a bisimulation quotient or a proof of soundness for Clang lowering.
