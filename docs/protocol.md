# Checking callback shutdown

Use `--protocol` to check a hand-written model of one object's shutdown.
After `./build.sh`, run the [cache example](../examples/protocol.json) from the project root.
Choose a fresh path for the optional report.

```sh
./lifegraph --protocol examples/protocol.json --json build/protocol-result.json
```

The example exits with code 1. A callback can enter before the subscription is
disconnected. The shutdown thread can then destroy the cache while the callback
still uses it. Both `join` and `drop_cache` follow `disconnect`, but either may
run first. Append `["join", "drop_cache"]` to the input's `before` array to
make the field survive until the callback has returned. Rechecking gives
`[SAFE]` and exit code 0.

## Input

The JSON object contains a nonempty `events` array. Every event has a unique
nonempty string `id` and a `kind`. Array position imposes no ordering.
Optional `before` pairs `[a, b]` require event `a` before event `b`.
All IDs must exist and the resulting order must be acyclic.
Optional `max_states` sets a positive integer limit per search (default 100000).

The object starts subscribed. Each event occurs once in a complete schedule.

| Kind | Additional keys | Effect or requirement |
| --- | --- | --- |
| `stop` | | Requests shutdown. Callbacks can still start. |
| `unsubscribe` | | Suppresses future starts. Existing invocations continue. |
| `begin` | `callback`, optional `uses` | Attempts to start an invocation using the listed fields (default empty array). |
| `end` | `callback` | Follows its matching begin implicitly. Ends the invocation or does nothing for a suppressed attempt. |
| `drain` | | Waits until no callback is active. Later starts are possible while subscribed. |
| `destroy_field` | `field` | For a field listed in any `uses`, requires unsubscription and no active user of that field. |
| `destroy` | | Requires unsubscription, completed drain, no active callbacks and all explicit field destructions. |
| `release` | | Requires completed destruction of the object. |

Each `callback` names a single invocation with one begin and one end. Use
distinct names for multiple invocations of the same function. Field names
and callback names are nonempty strings. A field may have at most one
destruction event. Each of the remaining kinds occurs at most once.
The checker accepts partial models, so omitting `release` leaves that step
unchecked. A field mentioned in `uses` need not have an explicit destruction.

## Reading the result

- `safe` (0) means every modeled schedule passes the checks and completes.
- `unsafe` (1) gives a `reason` and a witness `trace` of event IDs. A blocked
  drain with unfinished events and no possible next step is a deadlock.
- Invalid input or a file error (2) produces a diagnostic on stderr.
- `unknown` (3) means the state budget prevented a conclusion.

The JSON report includes the original `status` and `states` count. For an unsafe
model, the checker tries adding ordering edges, first using the drain as a
barrier, then using individual callback ends. It returns a nonempty `repair`
only when a fresh check with those edges gives `replay` equal to `safe`.
The original exit code remains 1.

The checker also searches subsets of the candidate edges from both strategies.
It tries up to 256 subsets in increasing size, sharing one additional
`max_states` budget. The report counts distinct edges in `candidates`, subset
checks in `trials` and their states in `trial_states`. A true `minimal` means
the repair adds the fewest edges within this pool. If the search runs out of
budget, the checker may return a replayed repair with `minimal` set to false.
An empty repair leaves open whether another ordering would work.

The checker consumes only the supplied JSON. It cannot establish that the C++
implementation enforces these edges, lists every callback or implements the
assumed unsubscribe and drain semantics.

## Extracting a shutdown sequence from C++

With the [typed core](core.md) enabled, run the [annotated example](../examples/shutdown.cpp).

```sh
./lifegraph --core examples/shutdown.cpp --json build/shutdown-result.json
```

Look at the report's `shutdown` array. The function `early_drop` can destroy
`cache` during a callback. In `drained`, moving the wait ahead of field
destruction prevents that overlap. Both functions call the same helpers.
Ordinary core diagnostics about opaque helper bodies are separate from the
shutdown check, which trusts the annotations. Copy just `events` and `before`
from a row into a new JSON object to replay it with `--protocol`. To test a
proposed repair, append the pairs from `repair` to `before` and run again.

The extractor accepts a straight-line void function containing only direct
calls to zero-argument void free functions. Annotate the callees at declarations
visible to Clang. The first call registers one callback with a comma-separated
list of distinct field names, for example
`[[clang::annotate("lifegraph.callback:cache,log")]] void subscribe();`.
Names use ASCII letters, digits and underscores. A single begin/end pair
can interleave with the remaining calls. Their source order becomes the
shutdown thread's order. Use one annotation per helper from this list.

- `lifegraph.stop`, `lifegraph.unsubscribe`, `lifegraph.drain`
- `lifegraph.destroy_field:cache` for field `cache`
- `lifegraph.destroy`, `lifegraph.release`

The annotation suffixes identify events in traces. Field names refer to the
same modeled object throughout. Check the names and event coverage manually.
The extractor does no field lookup, alias analysis or verification of helper
behavior. Branches, indirect calls, unannotated helpers, repeated events
and unsupported annotation formats cause the entire sequence to be skipped.
An absent row gives no safety conclusion. Use the JSON model for multiple
invocations or additional ordering constraints.
