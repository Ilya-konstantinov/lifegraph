# Reviewing raw pointer members

The `manual` array in the `--core` JSON report describes raw pointer fields with an observed allocation or deletion in a member definition. [Clang extraction](../src/core/manual.cpp) runs over submitted translation units before CFG lowering. [The decision procedure](../src/graph/manual.cpp) joins observations by class, field and method USR. An entry can coexist with an `UNKNOWN` CFG result. It never changes access checks, non-null assumptions, replay or certificates. No wrapper or smart-pointer protocol is inferred.

Use this query to inspect the acquisition and release sites in a project report.

```sh
jq '.manual[] | select(.name == "leveldb::TableBuilder::rep_") |
    {status, barriers, copy_move,
     sites: [.events as $e | .lifecycle_event_indices[] | $e[.]]}' report.json
```

In LevelDB 1.23, `table/table_builder.cc` constructs `rep_` with `new Rep(options, file)` at line 66. The destructor first deletes a child at line 74, then deletes `rep_` itself at line 75. Only the second delete releases this field. Local declarations such as `Rep* r = rep_` are borrows to inspect. Copy construction and assignment are deleted, and the class does not generate move operations. A reviewer still needs to preserve the child cleanup, the assertion on `closed`, and the documented requirement to call `Finish` or `Abandon` first.

## Decision procedure

A `REVIEW` row requires all of the following structural checks.

* A private, non-mutable, non-volatile raw pointer has a covered constructor and destructor. Each ordinary constructor initializes it from matching scalar or array new, directly or through one body assignment after an omitted or null initialization. Placement, nonthrowing, explicitly global, conditional or type-changing allocations block review.
* One direct matching delete occurs in the destructor. A simple `if (p) delete p` is accepted. Other conditional releases, an explicit control transfer that can bypass cleanup, an indirect release, a repeated release or a later observed use block review.
* Copy and move operations are deleted or suppressed. Unresolved implicit operations, custom operations, inherited operations, missing definitions, friends, method templates, skipped units and detected definition conflicts are barriers.
* The scan finds no other pointer writes or visible escape such as returning a local alias, passing the pointer to a function, or taking the address of an array element.

A `BLOCKED` row has a null proposal. The barriers describe insufficient evidence or conflicting observations. They do not establish that the C++ program has a defect.

## Reading the evidence

`methods` records definitions, declarations without a body and deleted operations. `events` gives each site's method identity, name, role, location, operation, value category, structural context and receiver or local alias. `lifecycle_event_indices` indexes initialization, writes and releases in that array, starting at zero. The order groups observations by method, with lexical traversal within a body. It does not impose an execution order across calls. An `omitted` entry describes a missing direct initializer. Look for a following body assignment in that constructor.

The scan covers concrete, non-template, explicitly declared methods of non-system records. It follows simple direct pointer copies to locals and recognizes selected syntactic guards. It does not perform general alias analysis or prove control-flow dominance. Visibility outside inspected definitions, indirect access through the owner, address arithmetic, subobject aliases, callbacks, hidden deallocation by pointee methods, concurrency and exceptional exits require independent review. An absence of reported rows does not show that a project has no manual ownership. Check ABI, allocation contracts, whether the pointee is complete at the destruction site, exception safety and resource destruction order before editing any source.

[CLI tests](../tests/manual.py) cover multiple translation units, direct and array ownership, constructor body assignments, indirect releases, copy and move hazards, missing definitions, access control, and conflicting allocation or release sites.
