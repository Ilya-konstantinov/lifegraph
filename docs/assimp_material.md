# Local material owners in Assimp 5.4.3

The experiment asks whether the extra owner created by a local copy matters
during Blender mesh conversion. It checks two sites independently by applying
one edit and then adding the second. All source lines refer to the unmodified
`code/AssetLib/Blender` directory.

## Lifetime argument and predictions

`ConvertMesh` takes a `const Mesh*` (`BlenderLoader.cpp`, line 711).
`Mesh::mat` stores shared owners (`BlenderScene.h`, line 485). Indexing the
vector returns an existing slot (`BlenderDNA.h`, lines 151–166). Both edits
require that the mesh and the corresponding owner stay live, the slot remain
stable, and no competing mutation or callback replace that owner. They also
assume other code does not rely on the transient strong count.

* At line 943 the local `pMat` reads texture slots and UV names. The map stores
  UV data pointers, and no material handle leaves the loop (lines 943–958).
  The helper reads custom data layers (`BlenderCustomData.cpp`, lines
  165–180). No code on this path writes the material vector. The candidate
  uses `auto* const pMat = (mesh->mat[m]).get()`. The expected strong
  counts before, during and after the local scope are `n,n+1,n` originally
  and `n,n,n` with the observer. The edit leaves UV data ownership unchanged.
* At line 788 the local `mat` participates in a search and sometimes an
  owning insertion into `conv_data.materials_raw` (lines 789–797). That
  separate deque supplies material conversion later (lines 630–692).
  A raw pointer cannot replace the shared handle in these operations
  directly. The second edit uses `const auto& mat = mesh->mat[it.first]`.
  Inserting into the deque does not invalidate the mesh vector reference.
  Expect one fewer owner during the local binding, and a final count of
  `n+1` on insertion or `n` on reuse in every build.

## Check the conditional certificates without rebuilding Assimp

With the Lifegraph core executable, Lean 4.12.0, Assimp 5.4.3 under
`build/public/assimp-5.4.3` and an existing
`build/public/project-assimp/compile_commands.json`, run

```sh
python3 benchmarks/assimp_copy_scopes.py
```

[The benchmark](../benchmarks/assimp_copy_scopes.py) selects the
`BlenderLoader.cpp` translation unit from that database and requests both
`--copy-site` edits with `--assume-stable-copies` and `--cert-dir`. It prints
a fresh output directory under `build/` containing the JSON report, log,
review diff and two Lean files. It runs `git apply --check` and verifies that
the source bytes are unchanged.

**The joint edit remains REVIEW. Its lifetime is UNPROVEN and whole-function
replay is UNKNOWN.** The declarations parse together. Each individual
projected scope is CHECKED with a conditional PROVED certificate. The two
certificates do not establish the stability assumptions or jointly certify
the C++ transformation.

| Binding | Acquisition removed | Evaluated uses retained | Cleanup removed in this run |
| --- | --- | --- | --- |
| `mat` | 788:39 | 791:52, 797:51 | 788:39@cleanup:136:1 |
| `pMat` | 943:41 | 947:17, 947:34, 949:89 | 943:41@cleanup:92:2 |

Locations are one-based line and column pairs. The audit includes both
`sizeof` operands at 945:40 and 945:61 as unevaluated. Neither produces a
use event. The checker compares the evaluated source coordinates with both
the projection and the CFG events. It checks that the removal list contains
exactly the acquisition and its matching release. Cleanup IDs depend on
the CFG numbering, so the benchmark checks the release against its own
block. The deque insertion at 797:51 remains a use. The helper call at
949:41 retains an explicit review obligation for read-only effects.

The contract assumes an independent live owner, a stable slot and value
across calls and threads, and unchanged effects independent of the transient
count. It covers normal control flow only, excluding unwinding and nonlocal
exits. Under this contract [Count.lean](../formal/Count.lean) checks that the
edited projected count stays at one and each original use occurs with the
extra local owner present. This one represents an assumed independent
owner. Other live handles need not be counted in that projection. The
instrumented runs observed initial counts of 3, 4 or 12 at `pMat`.

## Reproduce the import comparison

From the checkout on Linux with Clang, CMake, Python 3 and a local Assimp
5.4.3 tree, run

```sh
bash benchmarks/assimp_material.sh build/public/assimp-5.4.3
```

[The script](../benchmarks/assimp_material.sh) builds in a fresh directory
under `build/`. [Instrumentation](../benchmarks/assimp_material.py) starts
from a clean source file for each build. It reads `use_count()` on the
existing vector entry just before binding, immediately afterwards and after
scope exit. The `.trace` files record the model, entry event, site, three
counts and either deque insertions or successful UV layer lookups. The
checker requires paired events, matching paths, predicted counts and
identical before and after counts between the three instrumented builds.

For a fourth build, the script restores the clean loader in its private
copy and applies the exact `changes.diff` produced by Lifegraph against
the CMake compilation database. It rebuilds and relinks without local
reference-count instrumentation. It compares `generated.log` and
`generated.bin` with the instrumented original. Only the first three
builds supply ownership observations.

## Results

| Local binding | Visits | Original extra owners | Observer build | Both edits |
| --- | ---: | ---: | ---: | ---: |
| `pMat` | 34 | 34 | 0 | 0 |
| `mat` | 34 | 34 | 34 | 0 |

Counts in the table sum local acquisitions over all visits. Both sites ran
on 22 of 26 models. The `mat` search inserted 27 owners and reused seven
existing entries. Both UV layer hits occurred in
`plane_2_textures_2_texcoords_279.blend`. The latter path has limited
coverage in this corpus.

All four builds agreed on 25 successes and one failure
(`BlenderDefault_262.blend`). [The client](../benchmarks/assimp_material.cpp)
compared 22,641,646 bytes covering material property keys, types, indices,
semantics and data, mesh material indices, positions, normals, faces and
all present texture coordinate channels. All compared bytes matched.
Other scene data such as embedded texture payloads and node hierarchies
were outside this check.

The first edit removed 34 local acquisitions and their corresponding
releases. The second removed 34 more while preserving all deque insertions.
These figures describe owner operations in instrumented imports. They do
not measure machine instructions, atomic operations, peak memory or
elapsed time. The data support a local simplification under the stated
lifetime assumptions. They do not establish an import speedup.
