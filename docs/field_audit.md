# Reviewing shared fields across translation units

Run `./lifegraph --core --project BUILD --json audit.json` with a compilation database. The top-level `field_audit` section remains available when the CFG analysis reports `UNKNOWN`. Restricting the analysis root does not restrict the syntax index. It can restrict the available instance snapshots. Use a fresh output path for each run.

The [indexer](../src/core/field_audit.cpp) visits active project declarations, headers, function bodies, initializers, templates, available instantiations and lambdas once per translation unit. It keeps stable declaration USRs with a translation-unit suffix for internal linkage. The [report](../src/graph/field_audit.cpp) merges matching observations. Conflicting field definitions are listed in `conflicts` and excluded. Only standard ownership templates and explicit shared-type contracts provide smart-pointer semantics. A class with overloaded pointer operators alone gives no such contract.

## Reading the evidence

* Look up each candidate by `field` in `fields`. The declaration, use coordinates, enclosing functions and resolved callees are available there. Overloaded assignment to a field records a write. Assignment to an object reached through the field records an access to the field. Taking its address or a mutable alias raises a separate risk.
* `mutable_ref` marks a possible write. Follow `callee_usr` and the zero-based `parameter` into `reference_effects`, keyed by `function_usr` and `formal`. The search follows mutable-reference forwarding through definitions in other translation units, with one visit per function and formal parameter. A reset or assignment in any branch counts as an observed write. A missing definition, indirect call or virtual dispatch can have additional effects. `direct_read` covers direct field accesses. `observed_read` also includes reads of forwarded parameters.
* `symmetric_fields` lists reverse type edges, including other self-links on the same record. `same_mutable_parameter` identifies peers passed to the same resolved mutable formal. `loop_step` recognizes an assignment such as `p = p->edge` inside a loop by matching the variable declarations. `traversed_peers` lists peers used in that pattern. `review_basis` summarizes the strongest available observation. A missing observed step does not establish that a field is never traversed.
* `type_cycle` means the edge lies in a strongly connected component of the modeled ownership type graph. `breaks_type_component` tests whether removing only this declaration makes that entire component acyclic. A pair of shared self-links still has a type cycle when one becomes weak.
* `instance_cycle` requires a matching field USR on an internal strong edge of a cyclic object component in a supplied snapshot. `instance_witnesses` lists the modeled objects, function and location. A false value means no such witness was supplied. It cannot rule out a cycle on another path or input.

## Assimp 5.4.3 example

For a focused check, select the two importer translation units in the existing compilation database.

```sh
blender=build/public/assimp-5.4.3/code/AssetLib/Blender
./lifegraph --core "$blender/BlenderScene.cpp" --with-tu "$blender/BlenderLoader.cpp" \
  -p build/public/project-assimp --json importer.json
```

| Declaration in BlenderScene.h | Direct evidence in this check | Interpretation |
| --- | --- | --- |
| CollectionChild, line 160 | BlenderScene.cpp lines 119–120 pass both handles to the same output parameter. BlenderLoader.cpp lines 246 and 261 advance through next. | Review prev first. The reader still requires a mutable handle. |
| GroupObject, line 139 | BlenderScene.cpp lines 609–610 pass both handles to the same output parameter. Neither has a recognized loop step. | These observations cannot select a direction. |
| Base, lines 738–739 | BlenderScene.cpp line 313 clears the raw prev. Lines 320–321 load and dereference next. BlenderLoader.cpp lines 282 and 291 advance through next. | Only next is a shared candidate. A recursive type alone is insufficient grounds for weakening it. |

In BlenderDNA.inl, ReadFieldPtr resets its output at line 204 and passes it to ResolvePointer at line 209. ResolvePointer resets it at line 413, consults the cache at line 431 and invokes allocation at line 444. A replacement needs a compatible loading path and an independently justified owner. Neither translation unit supplied a cycle witness for these fields. The separate [construction scenarios](../benchmarks/assimp_fields.cpp) deliberately create reciprocal edges. They produce snapshot witnesses for both shared directions in CollectionChild and GroupObject and none for Base. Those scenarios do not establish which links a particular imported file contains.

## Review boundary

All candidates remain `REVIEW` with `edit_authorized: false`. This index supplies no replay certificate. Check an independent owner and lock failure handling for weak references. A borrow also requires stable storage through every use and proof that no use needs ownership. Audit constructor and aggregate copies, alias escapes, serialization, callbacks, synchronization and external clients. Rebuild and replay after changing the representation.

`partial_input` records skipped input files. Even with no skipped files, system headers, inactive configurations, implicit operations, uninstantiated dependent members, pointer-to-member dispatch and arbitrary alias flow may hide uses. `unresolved_members` reports locations of unresolved member syntax. Template patterns and their concrete instantiations can both appear there or in the use index. The analysis does not infer a runtime execution count from these observations.
