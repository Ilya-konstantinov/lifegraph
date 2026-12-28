# Synthetic object lifetime checks

Run `./lifegraph --core example.cpp --json build/example.json` with a fresh
output path. Inspect `lifecycle.scenarios` to see what the model observes
when a constructor runs and its destructor follows immediately on the same
local object.

```cpp
struct Page {
  int *data;
  Page() : data(new int(0)) {}
  ~Page() { delete data; }
};
```

Analyzing `Page::Page` in isolation leaves the allocation reachable through
the caller's object. The constructor entry can therefore remain `UNKNOWN`.
The synthetic scenario observes the matching delete and reports `LIVE`.
Removing that delete while retaining an empty destructor yields `INVALID`
for the unreleased allocation. A missing destructor definition yields
`UNKNOWN`. See [the CLI tests](../tests/lifecycle.py) for these cases.

## How to read a scenario

Each selected constructor has a separate row. The `constructor` and
`destructor` IDs refer to entries in `ir`. The two definitions must share
the same declaring record ID, including translation-unit identity where
applicable. Overloaded constructors share the same destructor. The
`--root` filter applies to constructors. An ordinary function selected as
the only root produces no scenarios. A selected constructor may use a
destructor defined in another linked translation unit.

The checker allocates one local object, borrows its address, calls the
constructor, calls the destructor with that same address, then releases the
borrow and storage. It uses the ordinary interpreter and its input assumptions.
A by-value owner transfers into the constructor. The scenario supplies no
extra copy of that owner. A referenced owner stays live through the destructor.
Non-scalar inputs are assumed distinct and non-null, and raw input storage
is assumed externally live. Weak inputs with unknown lifetime remain
unsupported. Scalar inputs are abstract, so branches may include alternatives
that a particular concrete value would exclude.

- `LIVE` and `CONDITIONAL` describe completed modeled paths. The latter relies
  on input assumptions.
- `INVALID` means all represented terminal paths failed. `MAYBE` means some
  failed. Inspect `observations` for locations, actions, object IDs and paths.
  The sample includes up to 16 observations, with failures first.
  `observation_count` gives the full count.
- `UNKNOWN` covers missing or conflicting definitions, unsupported effects,
  ambiguous matches and budget limits. `executed` says whether the interpreter
  was invoked. A null destructor ID means no unique definition was matched.
  The report allows up to 512 executions per request in constructor ID order.
  Remaining eligible rows retain `UNKNOWN`. Each execution also has the
  standard interpreter limits.

The report labels every scenario `synthetic`. It does not insert the wrapper
into the linked program, change the findings for real entries or authorize
rewrites. It checks immediate destruction without intervening method calls,
moves or outside mutations. It makes no claim that a real caller invokes
this sequence, that a constructor returns normally on every input, or that
all resource protocols and exception paths have been modeled.
