# Lifetime checks for standard value types

The [standard library lowering](../src/core/lower_standard.cpp) recognizes the following declarations from system headers by their canonical Clang types. Aliases of the same type qualify.

| Type | Supported queries |
| --- | --- |
| `std::basic_string<char, std::char_traits<char>, std::allocator<char>>` | `size()`, `length()`, `empty()`, `capacity()`, `max_size()` |
| `std::vector<T, std::allocator<T>>` for unqualified built-in arithmetic T | `size()`, `empty()`, `capacity()`, `max_size()` |

A query must resolve to a nonstatic, nonvirtual, const, nonvolatile member of that exact specialization. It must take zero formal and actual arguments and return `bool` for `empty` or `size_t` for the other queries. A similarly named user method still goes through ordinary call analysis.

The receiver is evaluated. A query on a local variable, reference or supported pointer records an access to that object. For a field held by value the containing object must still be alive. For example, `owner.reset(); return stale->text.empty();` fails if resetting the last owner destroyed the object reached by `stale`. The analysis retains the access even when the caller ignores the result. It does not compute string lengths, capacities or truth values, so both branches of a query can remain feasible.

Empty construction of a local value or a field is supported. A local has a distinct lifetime ending at cleanup. The implementation accepts omitted field initialization, empty value initialization and a standard default constructor with no parameters or arguments. A constructor with an expression such as `std::vector<int> data(load_count());` cannot be replaced with an empty value. That case stays unsupported.

## Non-owning character ranges

The separate `std::string_view` model accepts the standard specialization `std::basic_string_view<char, std::char_traits<char>>` passed by value. A local copy or a further by-value argument borrows the same range. Copying the descriptor does not extend the lifetime of the characters.

* `size()`, `length()` and `empty()` inspect only the descriptor. They produce no character access or numeric fact.
* A scalar read using `view[i]` evaluates the index expression and records one access to the borrowed range. For example, `view[*p]` still checks the dereference of `p`. The caller must establish that each index is in bounds. No branch or index proof follows from a length query.
* The existing raw argument model assumes distinct, non-null, externally live input ranges throughout the call. A completed check on these inputs is conditional. This assumption excludes a null default view and does not establish that a caller supplied valid storage.
* The supported source is an existing by-value parameter or its local copy. Conversions from strings, pointers or literals, default construction, references or pointers to descriptors, view fields, changes to the descriptor, returned views and `data()` remain outside this model.

## Mutex lifetime under a local lock guard

The synchronous analysis accepts a default-constructed `std::mutex` held locally or as a field by value. For a local `std::lock_guard<std::mutex>` constructed with one mutable mutex reference, the guard slot borrows the mutex. Construction checks that the mutex is alive. Each modeled scope exit checks the same borrow again where the guard destructor would unlock. The guard does not retain the mutex owner. For a member, the analysis tracks the lifetime of the containing object.

For example, consider `auto box = std::make_shared<Protected>();` where `Protected` contains a mutex. In `{ std::lock_guard guard(box->mutex); } box.reset();` both accesses occur while the owner is alive. Moving the reset inside the braces drops the last owner before the unlock and yields an invalid access at cleanup.

The check assumes successful acquisition, an initially available mutex, normal synchronous cleanup and external synchronization of all other accesses. It tracks no lock state or ordering between threads. A `LIVE` result cannot establish freedom from deadlocks, recursive locking, data races or concurrent destruction. A reference parameter also requires the usual external lifetime assumption. The summary excludes `adopt_lock`, custom lock types, guard escape or transfer, manual lock operations and unresolved mutex expressions.

## Scope of the model

* The ownership graph covers the value object and its containing object. Internal storage and allocator traffic are outside it. The model assumes normal completion, ordinary standard-library behavior and no observable allocation hooks or hidden external aliases to the storage.
* Custom traits or allocators, volatile objects, reference members, containers of pointers and containers of user-defined elements fall outside these summaries. Existing dedicated summaries for ownership containers are separate.
* For owning strings and vectors the summaries do not implement copying, mutation, escaping storage, indexing, iterator validity, `data()`, `c_str()` or by-value calls. An unsupported receiver or operation can still produce `UNKNOWN`. In particular, a valid lifetime result gives no guarantee about buffer bounds or exception safety.

Run `python3 tests/standard_types.py` after building the typed core to exercise the supported cases and negative controls.
