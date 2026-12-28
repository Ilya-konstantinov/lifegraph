# Reviewing local copies of shared handles

`--core` emits `copy_audit.copies[]` for local copies found during the same
Clang AST traversal as the parameter analysis. This inventory covers the
parsed translation units independently of the execution root and whether
a function's complete CFG was supported. It can overlap with the checked
plan. It never certifies or applies a rewrite.

## Two different questions

* `api: OBSERVER` identifies recognized observations of the pointee or
  nullness. `status: REVIEW` also requires the absence of the recognized
  lifetime hazards. For example, a scalar read through `copy.get()->n`
  is observational, but `source.reset()` can make the copy the last owner.
  Returning or storing `copy.get()` blocks the substitution.
* `handle_reference.status: REVIEW` is a separate possibility when a
  handle comparison or a standard container copying from a const reference
  needs the original owning type. A local `const auto&` still allows the
  destination to receive its own copy. Verify the stability of the **slot**
  as well as the object, throughout the call and possible reallocation.
  The source and destination must be independent. The main status can be
  `BLOCKED` in these rows. The `handle_references` count is separate from
  `review`, and `review + blocked` counts all sites.

All inventory rows in `copy_audit` have `lifetime: UNPROVEN`. A separate `copy_review` object records the evidence for an explicitly selected change. Inspect `uses`, `effects`, `reasons`
and `assumptions` together. An observer does not guarantee that another
strong owner survives. Check aliases, reference-count observations, weak
locks, custom deleters, callbacks, exceptions, destructor timing and
concurrent access. For a cast, preserve the original conversion and the
possibility of a null result. For a range, ensure the container and the
current element remain stable throughout each iteration. A reference to
an element may dangle on reallocation even if the pointed-to object lives.

## Assimp 5.4.3 example

With a compilation database containing the Blender importer, run

```sh
./lifegraph --core build/public/assimp-5.4.3/code/AssetLib/Blender/BlenderLoader.cpp \
  -p build/public/project-assimp --json review.json
```

In `BlenderImporter::ConvertMesh`, `pMat` at line 943 reads
`mesh->mat[m]`. The uses include unevaluated operands on line 945,
texture inspection on line 947 and construction of a string argument on
line 949. Check that `getCustomDataLayerData` and indirect effects leave
the original material and slot intact. Its input types alone cannot
guarantee this. In contrast, `mat` at line 788 participates in
`std::find` on line 791 and `materials_raw.push_back(mat)` on line 797.
The destination needs ownership. Only a reference to the source handle
is considered here, with the original insertion preserved.

## Generating a review diff

After checking the two rows above, select the declarations by file and
one-based line number. Pass one `--copy-site` per declaration and choose
unused output paths. For this checkout, run from the project root.

```sh
src=build/public/assimp-5.4.3/code/AssetLib/Blender/BlenderLoader.cpp
./lifegraph --core "$src" -p build/public/project-assimp \
  --copy-site "$src:788" --copy-site "$src:943" \
  --review-diff blender.diff --json blender-review.json
git apply --check blender.diff
```

The proposed `const auto& mat = mesh->mat[it.first];` keeps the
`push_back(mat)` owner copy. The other edit proposes
`auto* const pMat = (mesh->mat[m]).get();`. When a selected local already
uses `.get()` for a recognized raw read or comparison, the generator can
choose a reference to the handle so the call remains valid.

The native core stages edits together per selected main source file and
parses the result with that file's compilation flags. It leaves project
sources untouched. The JSON `copy_review` object records `parsed`,
`lifetime`, `base`, `path` and the original byte ranges and both versions
of the text in `edits`. Coordinates refer to the original bytes. Run
`git apply --check` from the directory in `base`, usually the invocation
directory. If a selected file lies outside it, the generator uses the
common parent of the selected files. Use the absolute patch path when
changing directories.

Repeated sites, multiple copies on one line, missing lines, sites without
an eligible edit and edits that fail parsing prevent diff generation.
A header included by the selected translation unit is insufficient on its
own. The requested file must be a main source in the analysis. Selecting
a line marked `BLOCKED` is possible only for a separately identified
`handle_reference` review. A successful parse does not check the lifetime
assumptions, changed overloads, link behavior or other build configurations.
Review the patch and the corresponding `copy_audit` rows against the same
source revision before considering a change.

## Direct arguments to a linked function

A pointer passed to a helper can be retained. The lexical audit keeps
`get_escape` blocked. For a direct free function with one by-value pointer
parameter, a separate `replay_edit` may let the typed checker examine
the linked definition and its callers. Try this from the project root.

```sh
./lifegraph --core --project examples/core \
  --copy-site examples/core/client.cpp:5 \
  --review-diff build/preview.diff --json build/preview.json
git apply --check build/preview.diff
```

The proposed declaration is `auto* const view = (owner).get()`. The
associated call changes from `draw(view.get())` to `draw(view)`.
`copy_review.argument_edits` gives the additional byte ranges. For this
form, reparse and lifetime replay must both succeed before the CLI writes
a diff. An unresolved callee, a second escape, a changed callee in the
rebuilt CFG or use of the copy as the last owner prevents the edit.
[Tests](../tests/get_arguments.py) compile and execute the two-file example.

## Checking the edited program

The [native reviewer](../src/app/copy_review.cpp) verifies the definition
inventory of each edited translation unit and reparses the combined
changes. It always labels a proposed diff `REVIEW`. The [lifetime replay](../src/core/edit_replay.cpp)
can independently report `copy_review.lifetime = CHECKED` for direct
pointee borrows. Each selected site must be part of the checked local
plan. The rebuilt IR must match the intended substitution, including
the other functions in the edited translation units. Clearing a raw slot
at the old end of scope aligns checkpoints and allocation identities after
the automatic owner destructor disappears.

Replay compares the original, the selected subset of substitutions and the
rebuilt program over affected modeled entries, with a limit of 256 entries.
It compares paths, access observations, live objects, returned and consumed
values, points-to sets and heap outcomes. Read `replay.entries`,
`replay.conditional` and `replay.outside_scope` together. In particular,
`--root` may omit other clients of the edited function. Unseen indirect
callers, unmodeled dependencies and configurations require separate review.
The check does not prove equivalence of scalar results or generated code.

Using the handle's type in an unevaluated expression can change program
behavior even if the edit compiles. [Type inspection](../src/core/type_observations.cpp)
blocks substitutions involving `sizeof(copy)`, `decltype(copy)` and
similar uses. A direct `sizeof(*copy)` or `sizeof(copy->field)` can inspect
the unchanged pointee type. These expressions create no evaluated read
of the copy. [The regression test](../tests/review_safety.py) includes a
pair of edits that would jointly switch a branch.

For a supported range loop over a vector of shared handles, the edit spans
only the type and identifier preceding the colon. The new declaration is
`const auto& name`. A converting copy that adds const to the pointee is
eligible only for the restricted vector size queries described in the
[DXF experiment](assimp_dxf.md). Check pointee qualification, overload
resolution and iterator validity. [Range tests](../tests/range_copies.py)
cover an overload that would select a different method.

Handle references and unsupported callers normally leave the lifetime
`UNPROVEN`. For an independent check with additional assumptions, append
`--assume-stable-copies --cert-dir build/copy-proofs` to the selection
command and choose new output paths. Each `copy_review.stable_copies`
item projects one declaration, its evaluated uses and automatic cleanup
on normal CFG paths. A [conditional certificate](count_certificate.md)
establishes the count obligations under stable ownership, a stable slot
and count-independent effects. It cannot change the whole-edit verdict
or establish those assumptions in the program.

## Scope of the evidence

`src/core/copy_audit.cpp` uses lexical scope and declaration identities.
It recognizes ordinary lvalue copies, element access, range variables,
assignments and standard shared pointer casts. Aliased type names are
resolved by Clang. A custom template needs an explicit `--shared-type`
setting and independent verification of its semantics. The analysis
checks visible mutations until the end of the enclosing scope and
conservatively treats different indices of the same collection as
overlapping. It can flag unreachable statements and effects after the
last read. It does not reconstruct all flows, implicit destructors,
aliases or effects inside other functions. Indirect calls and opaque
external effects can block review. Const receivers and direct functions
with only scalar or const input parameters require a manual effects check.
Standard library calls are screened for recognized owner operations,
not exhaustively modeled.

When present, `edit` identifies a possible review-diff location.
`file` is an absolute path and `[start,end)` is a byte interval in the
original file. It runs from the first declaration token through the semicolon for a stand-alone declaration, or through the variable name for a range declaration.
`source` is the right-hand expression. The coordinates apply only to the
analyzed revision. Recheck the text, preserve all uses including
`.get()` and comparisons, and recompile every affected configuration.
An interval alone gives no authority to edit the file.

Run `python3 tests/copy_audit.py` for the inventory and
`python3 tests/copy_diff.py` for end-to-end CLI and patch checks.
