# Holding an additional owner

A local field change can preserve the modeled use sequence and still require an extra condition on other clients. For each representative snapshot preceding final cleanup, Lifegraph checks the selected field changes together. See `borrow_plan.external_owners` and `field_plan.external_owners` in the core report. The two plans are separate alternatives.

After applying one plan, release all current external owners. Allow some objects to be kept independently by an outside observer. Could the source of a changed edge remain alive while its target expires? A row with a witness shows the smallest number of extra objects needed, the retained objects, the source and the expired target. An expired borrow requires a separate lifetime rule. A weak observer can check the result of a lock. Neither a witness nor its absence establishes which outside owners are possible in the application. An empty list means no relevant snapshot was checked.

For a fixed strong graph let L(R) be the stable live set with external roots R. After repeated removal of unsupported vertices, L(R) consists of all vertices reachable from R together with those reachable from a cycle. To see the reverse inclusion, follow incoming edges of a surviving vertex backwards until a root or a repeated vertex is reached. The graph is finite. Thus L(R) = L(∅) ∪ Reach(R), where reachable vertices include each root itself.

Suppose a changed edge u → v has u in L(R) and v outside L(R). If u survives without outside owners, the empty set is already a witness. Otherwise L({u}) is contained in L(R) because L(R) is closed under outgoing strong edges. Holding just u suffices. The [checker](../src/graph/retention.cpp) tries these two possibilities, prioritizing the empty set. The [independent oracle](../tests/retention.cpp) exhausts all external owner subsets on three vertices for every strong graph and every ordered pair.

The argument assumes a fixed graph, ordinary reference counting and no allocation changes, callbacks, resurrection, hidden ownership or destructor side effects. An ownership edge identifies the managed object. A different designated address needs its own reasoning. See the [Assimp converter experiment](assimp.md) for a held-tail case.

## Lean proof

[Retention.lean](../formal/Retention.lean) defines `Alive` as the union of
all sets whose members have support from roots or from within the set.
`completed_trace` applies [greatest](../formal/Reachability.lean) to identify
this greatest postfixed point with the result of any completed deletion
trace. The key lemma `absorbed` takes two root sets R and S with S contained
in L(R). The union of L(R) and L(S) still has support under R, so maximality
gives L(S) ⊆ L(R). Taking S = {u} proves `source_suffices` directly, without
assuming a characterization by paths or cycles.

`minimum` compares all eligible instances of one field in one edited snapshot.
It proves that a witness for any external root set exists exactly when there
is a minimum witness retaining either no object or just the chosen source.
The cost comparison covers every finite list of roots, hence every finite
set by listing each object once. Separately, `traversal` proves the formula
L(R) = L(∅) ∪ Reach(R) used by the forward search. The proof takes the
edited graph and eligible instances as inputs. Extraction, the C++ traversal
implementation and tie-breaking remain outside the proof.

Run these commands from the repository root with Lean 4.12.0.

```sh
mkdir -p build
.deps/lean-4.12.0-linux/bin/lean -o build/Reachability.olean formal/Reachability.lean
LEAN_PATH=build .deps/lean-4.12.0-linux/bin/lean formal/Retention.lean
```
