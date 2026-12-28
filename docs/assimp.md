# Assimp Blender back links

Run from the Lifegraph checkout with a local Assimp 5.4.3 source tree, Clang,
CMake and Python 3.

```sh
CMAKE_BUILD_PARALLEL_LEVEL=3 bash benchmarks/assimp_links_import.sh build/public/assimp-5.4.3
```

[The script](../benchmarks/assimp_links_import.sh) copies the tree into a fresh
directory under `build/` and prints the path. It builds and relinks the probes
for each variant. Files with the suffixes `.log`, `.bin` and `.fixture` contain
the model summaries, selected mesh data and converter checks respectively.
The two modified variants retain the original call to `ReadFieldPtr` in a
temporary shared owner, then store a weak pointer or a raw address in `prev`.
They leave `next` strong.

## Full imports

For the 26 files in `test/models/BLEND`, all three builds succeeded on 25 and
failed on `BlenderDefault_262.blend` with the same pointer resolution error.
The summary logs and 22,572,080 bytes from [the mesh probe](../benchmarks/assimp_blender_probe.cpp)
matched byte for byte. The probe includes vertices, normals and face indices,
but omits some scene data such as material properties. Each build converted a
single `CollectionChild` in `box.blend` with a null predecessor and zero
`GroupObject` records. These files cannot establish whether a reciprocal
link retains either node type.

## Converter check

[The fixture](../benchmarks/assimp_fixture.cpp) parses the DNA schemas directly
from `box.blend` (2.93) and `BlenderDefault_276.blend` (2.76) using Assimp's
`SectionParser` and `DNAParser`. It builds an in-memory parent and three
separate node blocks using the parsed offsets. The list stores first and last
addresses and both directions between adjacent nodes. Payload pointers are
null. No synthetic model file is imported or written.

* For `CollectionChild`, the entry is `Structure::Convert<Collection>`. It
  reads the embedded `children` list (Assimp 5.4.3,
  `code/AssetLib/Blender/BlenderScene.cpp`, lines 129–136).
* For `GroupObject`, `Structure::Convert<Group>` requests a pointer named
  `*gobject` (line 92). The 2.76 schema has an embedded `ListBase gobject`.
  The fixture verifies that conversion leaves the member empty and caches
  no nodes. It then calls `Convert<ListBase>` directly at the embedded field.
  This confirms behavior of the node converter only. The normal group path
  skipped it.

In both cases the actual `Convert<ListBase>` (lines 618–626) resolves the
head via the runtime type. Both node converters (lines 115–124 and 605–614)
read `prev` and `next`. Assimp caches nodes before recursion
(`BlenderDNA.inl`, lines 430–452 and 550–581). The fixture checks all three
node identities in traversal order, two predecessor identities, the tail,
three cache insertions and three cache hits including the tail lookup.

## Observed strong reference counts

Each triple is ordered from head to tail. Weak witnesses add no strong owners.
Both node types produced the same counts. The first three rows describe a
run without an extra owner. The last row is a separate run retaining the tail.

| Observation | Original | Weak | Raw |
| --- | --- | --- | --- |
| List and database alive | 3,3,2 | 2,2,2 | 2,2,2 |
| List released, database alive | 2,3,2 | 1,2,2 | 1,2,2 |
| Database also released | 1,2,1 | 0,0,0 | 0,0,0 |
| List and database released, tail held | 1,2,2 | 0,0,1 | 0,0,1 |

The database alone can mask the effect of strong cycles. Once it is gone,
the baseline retains three objects through reciprocal links. The probe breaks
the baseline cycles after measurement and verifies final counts of zero in
every build. These checks measure object lifetime, not allocator usage or
runtime speed.

For a backward link that must remain queryable, prefer a weak pointer. With
the tail held separately the fixture verifies that its predecessor expires
and `prev.lock()` returns empty. The raw variant would contain a dangling
address at this point. The probe never reads it after release. Assimp 5.4.3
traverses children forward in `BlenderLoader.cpp` (lines 246 and 261).
A raw link would require restricting every read to a period when another
owner keeps the predecessor alive. The held-tail case tests this assumption
outside normal import. The experiment supports weakening `CollectionChild::prev`
for the tested conversion path. It establishes no benefit from changing
`GroupObject::prev` for the tested full imports.
