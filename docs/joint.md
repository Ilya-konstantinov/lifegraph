# Joint ownership review

Run `./lifegraph --core examples/retention.cpp --json build/review.json` with
a fresh output path and inspect `joint_plan`. The top-level arrays
`local_borrow`, `field_borrow` and `weaken` identify one combination to review.
Use `plan.labels` for local sites and the field declaration IDs for fields.
`REVIEW` means the combination passed replay under the listed assumptions.
`NONE` means there is no proposal. Neither outcome authorizes a source edit.

## Why check the combination?

In the [regression fixture](../tests/joint.py), two objects keep each other
alive through `next` and `back`. A local copy of the first owner is used
after resetting the original. The cycle allows that copy to become a borrow.
Keeping the copy instead allows the back edge to become weak. Doing both
can destroy the first object before the use. The joint replay rejects the
combination and tries a smaller set.

## Scope of replay

The search uses local sites from the replayed owner selection, plus the
existing field borrow and cycle-breaking plans. Syntactic audits and count
contracts do not contribute candidates or discharge any checks.

- Each completed CFG entry connects all candidate declarations reached in
  that execution, including sites in callees. A declaration shared between
  entries connects them into one component. The search checks each component
  and re-executes the union on every entry in the accepted components.
- `entries` gives the scope of the final replay. `conditional` identifies
  entries that require the assumptions listed in their function records.
  `excluded` lists incomplete or failing entries with their status. A field
  observed in one of these entries is removed from consideration and appears
  in `blocked_fields`. Unknown code may hide additional uses. A selected
  `--root`, skipped translation units and unresolved calls limit coverage.
- Replay compares the explored control flow, reached sites, pointer targets,
  observations, input fields, return values, modeled argument transfers
  and pre-cleanup live objects. Control sets must match except for local
  owners explicitly converted to borrows. Locals must also preserve the
  full lifetime trace relative to replay of the field edits alone.
- Before final cleanup only selected field relations and local owner handles
  can change in a snapshot. The live set must stay unchanged. At exit the
  comparison permits a previously self-supporting graph to vanish if the
  selected edges explain its complete disappearance. Ambiguous partial
  changes to a surviving graph are rejected.
- When a field appears in both plans, `preferred_weak` records the choice
  of weak access. For every remaining raw store the checker requires a
  pre-cleanup snapshot showing the edge and tests [external owner retention](retention.md)
  after accounting for the proposed weak edges. A witness that the source can
  outlive its target rejects the combination. This covers the recorded
  snapshots only. Inspect transient field values, lock failure, external
  consumers, custom destruction and unmodeled interleavings separately.

## Search limits

The checker tries larger subsets first within each component of at most
12 proposals. It attempts at most 256 subsets per component. A second limit
charges twice the sum of baseline checkpoint counts plus one per entry per
trial against 100000 units. The final union has a separate replay.
`components` records the trials and stopping reasons. `rejected` contains
up to 24 failed combinations. `replays` counts executions during trials and
union checks, excluding baseline construction. A component result alone
does not survive a failed union. The candidate pool, weak preference,
conservative comparisons and search limits preclude a global optimality claim.
