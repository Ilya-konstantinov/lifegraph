# Reviewing shared ownership in function signatures

Run `./lifegraph --core --project BUILD --json review.json` with a compilation
database, or use `--core client.cpp --with-tu library.cpp`. Inspect
`parameters.parameters[]` in the JSON report. The counts under `parameters`
refer to formal parameters, including blocked references. The scan covers
all parsed units even when a root restricts execution. Compare the unit count
and skipped sources with the intended build before drawing conclusions.

## Reading a row

* `api: OBSERVER` means the uses of this formal and the reachable formals
  only need access to the pointee or a null test in the recognized syntax.
  A non-owning signature still needs review of method effects and callers.
* `status: REVIEW` adds a screen for visible risks. A move of the only
  owner into an otherwise read-only function, for example, leaves the API
  classification intact but sets `status: BLOCKED`. See `reasons`, the
  source locations in `uses`, and the argument origins in `calls`. An
  empty call list means that the scan found no direct callers.
* `lifetime: UNPROVEN` applies to every row. These rows never enter the
  checked owner selection or rewriting plan. The scan gives no proof of
  destruction order, thread safety, reference counts or binary compatibility.

For example, given `using P = std::shared_ptr<Image>;` and an integer field
`Image::n`, the following two functions can be reviewed together.

```cpp
int inspect(const P& p) { return p ? p->n : 0; }
int bridge(P p) { return inspect(p); }
```

The null test propagates to both rows, so a pointer preserves the empty case.
Without a null test, consider a reference only if every caller guarantees a
non-null target. Preserve the actual pointee qualifiers. Passing a handle
by const reference already avoids copying the handle. Changing such a
signature can simplify the API without reducing reference-count traffic.

## Caller obligations

Keep an independent owning handle alive and unchanged through the entire
call, including evaluation of sibling arguments, reentrant callbacks,
exceptions and nested calls. For a member or global owner, take a local
strong copy before invoking code that might reset it. Verify that the
control block actually keeps the **pointed-to object** alive, especially
for aliasing constructors and custom wrappers. Verify that no observer,
including a method receiving `this`, retains the pointer or a subobject
reference after return. A const method may publish `this` or invoke user
code. Also check weak locks, ownership-count observations, destruction
timing, external callers, overload resolution and ABI constraints. Compare
all changed signatures as a group. A local lvalue in the report is only
syntactic evidence, since another alias can invalidate it.

## Scope and algorithm

`src/core/parameters.cpp` visits concrete non-template function bodies and
constructor initializers outside system headers. It recognizes canonical
`std::shared_ptr` specializations and template names explicitly configured
through `--shared-type`. A configured wrapper needs independent verification
of copy and observer semantics. Typedefs and using aliases resolve through
Clang. A direct argument passing the handle along creates an edge from the
source formal to the target formal, keyed by function USR and zero-based
index. Internal linkage includes the translation unit path. The pass runs
independently of CFG lowering, so unsupported CFG operations can still
produce review evidence.

`src/graph/parameters.cpp` propagates observations, null tests, blockers and
hazards backwards to a fixed point. A recursive group requires a reachable
observation. An unresolved callee or reachable owner escape blocks its
forwarders. The report retains individual edges for following the cause.
A scalar read through `p.get()->n` is distinct from returning `p.get()`,
passing it on, or storing it. Copies outside direct forwarding, handle
operations, captures, virtual dispatch, indirect calls and unrecognized
expression contexts are conservative barriers. Calls with a temporary,
moved owner, nonlocal owner or sibling argument effects block review.
The analysis does not infer general aliasing, inspect every template
instantiation, model arbitrary operator or destructor effects, or establish
closed-world coverage. These limits can produce both missed opportunities
and candidates that must be rejected during review.

Run `python3 tests/parameters.py` for direct, recursive, cross-unit and
escape examples.
