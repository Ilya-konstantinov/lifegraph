# Intrusive count certificates

With `--core --contracts` and `--cert-dir`, each checked model receives its own
Lean certificate. The input to [verify](../python/lifegraph/formal/count.py)
is one item of `counts.models`. Replay an emitted file directly with Lean
4.12.0, for example `.deps/lean-4.12.0-linux/bin/lean Count0.lean`. The file
includes the [proof](../formal/Count.lean) and the concrete model.

## What Lean checks

One model has one resource, a fixed number of independent owners (`holds`),
an entry block and ordered events per block. Each state row is
`[block ID, original count, edited count, dead]` at block entry. The checker
starts both counts at `holds` with `dead = false`. Zero initially permits an
acquire. A release to zero sets the death flag, which survives control-flow
edges. After death only empty blocks may execute.

The original executes every operation. The edited sequence skips acquires
and releases at the specified removal sites. A release must have a count
above `holds` in each sequence that executes it. Uses must remain present
and have positive counts in both sequences. At every event boundary the
edited count must lie between `holds` and the original count, and either
both counts are positive or both are zero. At an exit both equal `holds`.

`count_closed` uses Lean's `decide` to check the initial state, all rows,
every event in order and membership of each block output in every successor
table. Missing a reachable row fails this check. Extra rows are allowed if
they also pass. `Count.Reach` follows events and arbitrary successor choices
without consulting the table or excluding invalid operations. By induction on
this relation, `count_safe` covers every finite prefix, including any number
of loop iterations. `Count.legal` and `Count.balanced` give the event and exit
conditions. No termination guarantee is needed.

## Local copies under an explicit assumption

`--assume-stable-copies` selects a projection for one local declaration.
The `stable_copy` contract assumes exactly one independent hold throughout
the modeled lifetime and assumes the rest of the code does not depend on
the change in count. The projection records the declaration as an acquire,
uses of the copy as uses, and each destruction site as a release.

The encoder and `Count.CopyShape` require one static acquire, one or more
static releases and at least one static use. The edit removes exactly all
acquires and releases and retains every use. Different control-flow exits
may have different release sites. The same declaration can execute again
after a previous iteration releases the copy.

`Count.copy_invariant` proves that every reachable prefix has edited count
one. `stable_copy_event` requires original count one before acquisition and
two before a use or release. At each exit both counts return to one. A use
after release therefore fails even though the independent hold still keeps
the resource alive. A successful replay proves these properties of the
projected events **conditional on the contract**. It does not show that the
independent owner is stable in the program, that aliases cannot invalidate
the copy or that the remaining code is insensitive to the count change.

## Scope of the result

The Python encoder requires a checked model, rejects unsupported events,
validates block references and maps source locations to dense site IDs.
It requires a reachable exit and reachable deletion sites. Each count
operation must have a unique location distinct from all use locations.
A protected contract requires one independent owner. Isolated models allow zero or one. Replay failures, including a timeout
or an existing destination, return `UNKNOWN`.

The proof assumes the supplied CFG, operation projection, resource identity,
contract and location mapping. It does not establish that the C++ methods
have only these effects or that other threads, callbacks, destructors and
source edits respect the model. The removal set need not be optimal.
Run `python3 tests/count_certificate.py` for a branching loop and negative
tests covering the transition rules, missing rows and malformed edits.
