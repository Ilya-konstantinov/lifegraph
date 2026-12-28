# LevelDB 1.23 and TableBuilder ownership

**Keep the review flag.** The private implementation pointer has an identifiable
single owner. Replacing it with `std::unique_ptr` preserves the table results
in the scenarios below. It also changes a public type trait in this build.
Clients that require a standard-layout class would observe a difference.

## Reproduce

From the Lifegraph checkout on Linux, using a local source tree, Clang with
AddressSanitizer, CMake, Python 3, patch and binutils, run

```sh
bash benchmarks/leveldb_raii.sh build/public/leveldb-1.23
```

[The script](../benchmarks/leveldb_raii.sh) prints a fresh directory under
`build/`. It copies the input, applies [the patch](../benchmarks/leveldb_raii.patch)
to one copy and builds two Debug shared libraries with up to three jobs.
Two additional instrumented copies log destructor entries and enable
AddressSanitizer with leak detection. Each library has its own client compiled
against its own headers. The harness disables optional compression, external
CRC32C and tcmalloc support. The local checkout lacks the bundled GoogleTest
sources, so this uses a [public API client](../benchmarks/leveldb_raii.cpp).
It does not run LevelDB's full test suite.

## Review against the original source

After [preparing the compilation database](core_projects.md#inputs), run
`./lifegraph --core --project build/public/project-leveldb --json build/leveldb.json`.
The `manual` finding for `leveldb::TableBuilder::rep_` reports `REVIEW`
with no recorded barriers.
The source locations below refer to unmodified LevelDB 1.23.

* `include/leveldb/table_builder.h` lines 28–39 and 82–89 expose an exported
  class with a private pointer to incomplete `Rep`. Copying is deleted and the
  user-declared destructor suppresses implicit moves. The patch keeps that
  destructor out of line, where the full definition is available.
* `table/table_builder.cc` lines 21–76 allocate one `Rep`, optionally allocate a
  filter builder, assert closure, delete the filter and then delete `Rep`.
  Direct initialization from `new Rep(options, file)` works with C++11. The
  patch removes only the outer delete. The unique owner's destructor runs
  after the destructor body, preserving the order. The filter remains
  manually owned. Its conditional allocation merits a separate review.
* At lines 95, 126, 147, 179, 199 and 256 the local `Rep* r` borrows the same
  object. Each initialization now uses `.get()`. The block builders store
  pointers into the implementation's options (lines 22–34 and 86–90).
  Ownership conversion leaves the heap object at a stable address.
* The caller still owes `Finish()` or `Abandon()` and retains responsibility
  for closing the file (header lines 30–39 and 63–73). RAII for the
  implementation cannot select a table completion policy. External
  synchronization requirements at lines 8–11 remain unchanged.
* The non-MSVC CMake build disables exceptions (lines 70–76). No exception
  safety improvement was measured. Nested filter cleanup would still need
  scrutiny if a future exception-enabled constructor could throw after that
  allocation.

## Observations

In the x86-64 Linux run with Clang 22.1.8, libstdc++ and C++11, each build
exercised these cases with and without a Bloom filter. Byte counts include
partial output on abandoned and unsuccessful writes.

| Case | Entries added | No filter | Bloom filter |
| --- | ---: | ---: | ---: |
| Finish empty | 0 | 74 | 123 |
| Finish populated | 1,024 | 67,047 | 68,550 |
| Abandon | 1,024 | 64,948 | 64,948 |
| Third append returns I/O error | 25 | 530 | 530 |

The original and patched libraries produced byte-identical output per case
and identical status strings. The client changed the block size during the
populated runs and requested periodic flushes. It reopened completed tables
with checksum verification, compared every key and value in forward and
reverse order and checked selected seeks. It checked that destruction left
the writer open. Both checked builds logged eight `Rep` destructor entries,
four immediately preceded by the filter destructor. No sanitizer errors
were reported. The baseline already released the measured objects.

The clean builds both reported size and alignment of 8 bytes, unavailable
copy and move operations, and a nonthrowing destructor. In
`plain-{original,unique}.layout`, `std::is_standard_layout<TableBuilder>`
changed from true to false. The 17 exported builder-related method entries
matched, including private implementation methods and duplicate constructor
and destructor names. Across the shared library, `nm -D --defined-only`
found 936 names before and 964 after, with 28 additional template symbols
and none removed. See `added`, `removed` and the two `.builder` files.

These checks do not certify binary compatibility across toolchains or
mixed header versions. Review client assumptions and rebuild dependents
before adoption. The demonstrated benefit is expressing the single owner's
cleanup in its type. No speed or memory reduction was measured.
