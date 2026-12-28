# Choosing a member release order

Run the following command from the project root with an unused output path.

```sh
./lifegraph --core examples/core_release.cpp --json build/release.json
```

In [the example](../examples/core_release.cpp), the last release of
`writer` publishes a result into `sink`. Implicit reverse member destruction
currently releases `sink` first. The modeled access in `Stage::~Stage` fails.
The proposed order is **release writer, then sink**. The report lists
release order, so a declaration order would read in reverse. One possible
local implementation for this particular example is to call
`p.writer.reset()` followed by `p.sink.reset()` at scope exit. Review other
exit paths and outstanding owners first. Resetting one handle may leave
other strong owners alive.

## How to read the result

The [planner](../src/core/release_plan.cpp) starts at failing entries
(`MAYBE` or `INVALID`) that reached an automatic member release sequence.
It groups sequences that share entry points and searches permutations by
breadth-first expansion of adjacent swaps. The first accepted permutation
has minimum swap distance in the explored component. The search stops
above 12 member positions, 64 entries, 256 trials or a work estimate of
100,000 baseline steps per component.

* `release_plan.orders` gives the original and suggested order using
  declaration IDs. Look up names in `field_audit.fields`.
* `checks` records each modeled entry after replay of the combined proposal.
  Previously failing entries must reach `LIVE` or `CONDITIONAL`. Previously
  successful entries must additionally agree on status, representative
  path count, heap outcomes, points-to and control sets, field accesses,
  returned and consumed values, and the multiset of access observations.
  This permits a different ordering of observations.
* `excluded` lists incomplete entries known to have reached a relevant
  sequence. Other unresolved calls can hide additional users. `components`
  explains search limits and `rejected` contains up to 16 failed trials.
  `REVIEW` may cover only some components. `NONE` means there was no
  eligible sequence in a modeled failure.

The interpreter reorders only contiguous automatic member releases on
supported local and heap objects. Explicit resets, arbitrary destructor
statements, initializers, base ordering and unrelated code stay in place.
Before changing declarations, check construction dependencies, layout,
ABI, external clients, exceptions and synchronization. This search does
not validate those properties or the observability of destructor effects.
Its recommendations are independent of the [joint borrow and weak-field
plan](joint.md) and the [callback shutdown protocol](protocol.md).

[Tests](../tests/release_plan.py) include a three-member reversal, an
incompatible second client, explicit resets and cleanup of a heap object.
[Destructor tests](../tests/destructor_order.py) also compare the modeled
order with instrumented C++ executions.
