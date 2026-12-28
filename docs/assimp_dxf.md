# Assimp 5.4.3 DXF logging loop

With logging enabled, one range declaration created 868 temporary shared
owners across five local models. Binding the existing handles by reference
eliminated all 868 acquisitions and corresponding releases in the measured
loop. With the null logger, the original loop ran zero times.

## Reproduce

From the Lifegraph checkout with a built core, Lean 4.12.0, Clang, CMake,
Git, Python 3 and the full local Assimp 5.4.3 test tree, run

```sh
bash benchmarks/assimp_dxf.sh build/public/assimp-5.4.3
```

[The script](../benchmarks/assimp_dxf.sh) copies the tree into a fresh
`build/assimp-dxf-*` directory and prints the path. It configures just the
DXF importer, with up to three parallel build jobs, and uses that build's
compilation database to request `--copy-site` at line 457 with
`--assume-stable-copies`. The output includes `review.json`, `review.log`,
`dxf.diff` and `proofs/Copy0.lean`. The script runs `git apply --check`,
applies the diff inside the copy and verifies that the complete loader source
differs in exactly the expected declaration.

## Scope of the edit

In `code/AssetLib/DXF/DXFLoader.cpp` lines 454–463, the guard checks whether
the logger is non-null. The message itself has verbose debug severity. The
loop traverses a const block and computes two totals before block expansion.
The generated change is

```diff
-            for (std::shared_ptr<const DXF::PolyLine> pl : bl.lines) {
+            for (const auto& pl : bl.lines) {
```

`DXFHelper.h` line 203 declares `lines` as a
`std::vector<std::shared_ptr<PolyLine>>`. The original binding creates a
converting copy with a const pointee. The replacement deduces
`const std::shared_ptr<DXF::PolyLine>&`. **The handle is const, the pointee
is mutable.** A reference explicitly typed as
`const std::shared_ptr<const DXF::PolyLine>&` would still bind a converted
temporary.

For this body, `positions` and `counts` are respectively
`std::vector<aiVector3D>` and `std::vector<unsigned int>` (`DXFHelper.h`
lines 173 and 176). Both calls select the const `size()` member with
either binding. Neither vector nor its containing block is modified here.
The logger receives the totals after the loop. A future mutable overload,
mutation or escaping handle would require a fresh review. The later
`entities->lines` loop at line 495 remains unchanged.

The conditional certificate reports **PROVED** for the projected copy.
It retains uses at 458:53 and 459:53 and removes the acquisition at
457:55 and its cleanup. This assumes a live independent owner, stable
source handle and value across calls and threads, preserved effects
independent of transient counts, and normal control flow. Whole-function
replay remains **UNKNOWN** and the source lifetime remains **UNPROVEN**.
The certificate does not establish those assumptions or overload equivalence.

## Measurements

[The client](../benchmarks/assimp_dxf.cpp) registers a verbose Assimp
logger and captures the unexpanded face and vertex totals without the
thread ID. It runs both uninstrumented versions (`original`, `generated`)
and two versions with [count instrumentation](../benchmarks/assimp_dxf.py)
(`copy`, `reference`). The latter keep the original range-for structure.
The probe snapshots each slot's strong count before the block loop, reads it
in the corresponding iteration, checks pointee identity and samples the slot
again after the loop. It also checks the accumulated size increments against
the actual log message. Each `pl` trace row records the three strong counts,
then the vertex and face increments.

| Model | Iterations | Logged unexpanded faces | Logged vertices |
| --- | ---: | ---: | ---: |
| PinkEggFromLW.dxf | 288 | 288 | 1,152 |
| issue_2229.dxf | 4 | 1,290 | 768 |
| lineTest.dxf | 3 | 3 | 9 |
| wuson.dxf | 1 | 3,732 | 3,205 |
| rifle.dxf | 572 | 572 | 1,716 |

The first four models in `test/models/DXF` account for 296 iterations.
The remaining 572 come from `test/models-nonbsd/DXF/rifle.dxf`.
Every measured triple was `1,2,1` for the copy and `1,1,1` for the
reference. Iterations count polyline handles, not faces.

All five files imported successfully. The four verbose runs agreed on the
target messages and mesh and material counts. A fifth run used the
instrumented original with the null logger and produced no iteration events
or target messages. All five runs agreed on 606,227 serialized bytes
covering mesh names, primitive flags, material indices, vertices, vertex
colors, faces, indices and material properties. The comparison excludes
other scene data such as the node hierarchy. It measures temporary owner
operations only and makes no timing claim.
