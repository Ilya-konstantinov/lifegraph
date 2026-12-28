# Checking control classes

Run `python3 tests/control_certificate.py` after building the Clang core and
installing Lean 4.12.0. The test runs `--core` on a small branching function,
joins the report's `functions` and `ir` by function ID and checks the exported
`control_classes` pairs against the actual blocks. It requires a nontrivial
merge. It also checks that Lean rejects a reversed successor list, a changed
condition and an invalid merge.

## Certificate

Each pair contains a block ID and its representative ID in the same function.
The test renumbers block IDs densely and interns labels. An empty block's label
is its condition slot (possibly empty). A block containing instructions has
its own unique label, disjoint from all condition labels. This preserves site
identity even when two instruction sequences look identical.

[Control.Stable](../formal/Control.lean) requires each representative to
represent itself. Every block must agree with its representative both on its
label and on the ordered list of representatives of its successors. The test
generates a concrete Lean graph and proves this condition by `decide`. This
check uses the output partition directly and does not repeat the refinement
algorithm in [controlClasses](../src/core/liveness.cpp).

`Control.same_trace` proves that any two blocks with the same representative
accept exactly the same finite words of successor indices and yield identical
label sequences, including the final block. A choice outside the successor
list gives `none`. For each first choice, stability gives matching successor
classes or two missing edges. Induction on the remaining choices therefore
covers cycles without a path-length bound.

The theorem assumes the encoded graph and labels. The test trusts the C++
extraction, JSON export and Python encoding. It checks one concrete partition.
It does not prove that the C++ algorithm always produces a stable or coarsest
partition, that branch choices are feasible, or that memory-state merging
preserves the full execution semantics.
