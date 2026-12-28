# Intrusive counts in the typed core

Run the counter analysis with a validated [version 1 contract](ownership.md#reading-a-version-1-contract). A prepared LevelDB 1.23 compilation database supports this example.

```sh
./lifegraph --core --project build/public/project-leveldb \
  --contracts benchmarks/leveldb-protected.json --json build/core-counts.json
jq '.counts.models[] | {name, mode, holds, status, reason, remove}' build/core-counts.json
```

[Extraction](../src/core/count_cfg.cpp) uses Clang's resolved declarations. Resource protocols come exclusively from the supplied contract. A class with similarly spelled methods contributes no facts unless its qualified name is configured.

## Two different questions

* `counts.sites` records explicit acquisition and release calls in inspected definitions, including callbacks and scopes that fail the modeling checks. Each row has a function USR, qualified names, resource, operation and absolute expansion location with line and column. The inventory describes source occurrences. It cannot establish callback invocation, order or dynamic frequency. `counts.excluded` identifies sites outside modeled scopes.
* `counts.models` projects an eligible function to the Clang control-flow graph of one resource. Each recognized operation maps to one CFG position. Blocks and successor IDs preserve branches, early returns and loops. A use means a configured observation, or a call receiving the protected handle under an explicit preservation assumption. Unsupported effects give a reason and preclude a removal. The model runs independently of the general heap interpreter.

## Entry assumptions

**Isolated** requires an explicit `entries` key matching a free void function, one non-null raw resource pointer, up to six Boolean parameters and `isolated_count_only`. The caller supplies `holds` as zero or one. Zero describes an object awaiting its first acquisition. The analyzer never substitutes the resource's allocation-time `initial` for the incoming count. External changes, observable count reads, hidden releases and exceptional control flow are outside the contract. Direct local pointer copies may name the same object. Assigning to the handle, exposing it through an address, passing it to an unmodeled function or using another receiver prevents a recommendation.

**Protected** requires `exclusive_guard_stable_owner_count_only`. The function constructs an automatic guard with the address of the configured mutex field on `this`, then declares a local resource pointer obtained directly from the configured getter on the configured container of this same object. Both declarations must be in the outer function body. The guard has automatic cleanup in the CFG. The caller guarantees that the lock excludes every competing owner change, the container retains one independent hold throughout the protected scope and the count operations have no synchronization effects.

Before the guard and between the guard and getter, the extractor accepts empty statements and ordinary local declarations of arithmetic or enumeration type. An initializer may use literals, enumerators, scalar value parameters and previously initialized locals in built-in scalar expressions. An uninitialized declaration cannot supply a value to another initializer in this prefix. Calls, field reads, assignments, increments, volatile accesses, pointers, references, static storage, custom cleanup and control transfers in the prefix prevent a recommendation.

Every other helper, constructor and automatic non-guard destructor in that scope requires an explicit `preserves` entry. A preserving helper must complete normally, keep the same owner and protection, retain no handle and leave the count unobserved. These contracts apply to all overloads of each named helper. Explicit unlocks, callback registration, virtual or indirect dispatch, unmodeled effects, ambiguous handles and guard use outside construction invalidate this projection. Scalar computations and writes to scalar output arrays assume valid storage disjoint from the protected state.

For [LevelDB](../benchmarks/leveldb-protected.json), `DBImpl::GetApproximateSizes` locks `mutex_` at `db/db_impl.cc:1451`, obtains `versions_->current()` at line 1452, acquires at 1453, passes the same object to two offset calculations per iteration and releases at 1464. The contract covers `InternalKey::InternalKey`, `InternalKey::~InternalKey` and `VersionSet::ApproximateOffsetOf`. Removing any of these assumptions leaves an unmodeled effect. The [site oracle](../benchmarks/leveldb_sites.json) includes the three cleanup releases at lines 1068–1070 even though the protected rule cannot justify a change in that callback.

When a direct call matches `unlock` or `callbacks`, the reason for `UNKNOWN` includes the configured callee and source position even if the surrounding signature also lies outside the supported subset. These are syntactic matches. Reachability and execution of a registered callback remain unproven.

In the LevelDB profile, `DBImpl::Get` releases the mutex at line 1139 and reacquires it at 1150. `NewInternalIterator` registers cleanup at 1097 and unlocks at 1100. A lexical guard alone cannot justify removing holds across these operations. `CompactMemTable` has no lexical guard and calls `WriteLevel0Table` at 557. Inspection of the callee shows an unlock and relock at 518–520. The extractor does not infer a transitive effect from the callee name.

## Reading a recommendation

[Replay](../src/core/count_analysis.cpp) checks the original graph and a joint set of omitted source sites. It tracks original and edited counts and whether the last owner has already released the resource. It requires prefix lifetime agreement, a live owner at each use, protection of the incoming hold, and balance at every modeled exit. Multiple branches may balance a common acquisition at different release sites. Branches are explored without tracking scalar correlations.

`CHECKED` reports a nonempty joint set in `remove`. `KEEP` means no nonempty tested edit satisfies the model after exhaustive search. `INVALID` reports a violation in the original model and `UNKNOWN` indicates a coverage gap or analysis limit. Treat a removal as conditional on the contract and the selected build configuration. In particular, review macros, overloaded helpers, exceptional paths, aliasing through other parameters and concurrent users before changing source. The tool leaves source files unchanged.

[Regression tests](../tests/count_cfg.py) cover direct aliases, branching, final-owner protection, unbalanced releases, lexical guard errors, mismatched receivers, mutation, callbacks, conflicting unlock declarations and removal of each preservation assumption.
