# Native safety and validation

This document describes maintenance constraints for the current native implementation. The public guarantees are described in [Public API and complexity](api.md).

The extensions target CPython 3.14 and 3.15 in standard and free-threaded builds. All use multi-phase initialization. The identity and proxy modules use heap types with interpreter-local module state. CPython type tokens identify compatible identity and proxy layouts during binary dispatch. The ordered module uses static types and explicitly rejects imports in subinterpreters that enforce extension compatibility checks.

The identity containers own their layouts and do not share storage with `dict` or `set`. `OrderedDict` uses CPython's dictionary layout and exported known-hash dictionary functions. The private `ordered.h` adapter uses the dict layout supplied by the active interpreter's headers. The extensions depend on APIs outside the stable ABI. An installed wheel must match both the CPython minor version and the GIL configuration.

Container storage uses CPython critical sections. Operations that borrow from two native owners lock both. For an identity keys view, the lock belongs to the underlying mapping. Iterators take a strong reference to their owner before locking both the iterator and the mapping or set. Critical sections can suspend at callbacks, so hold strong references across callbacks and recheck versions before reusing borrowed storage. GC traversal follows CPython's traversal protocol for heap types.

`OrderedDict` guards mutations against callbacks from key hashing and equality. Its node array mirrors the backing dict's entry indices. A change of keys table makes the array stale, and node lookup rebuilds it using stored hashes and canonical key identity without invoking Python. The linked list remains usable if allocating a replacement array fails. Lookup rechecks the order version and keys table after equality callbacks. Iterators own the mapping and check its order version before dereferencing a saved node. Item and value iteration probe by canonical key identity and take a strong value reference while locked. Pickling an iterator takes a GC-tracked snapshot of its state. Links are detached before GC clearing releases keys and values. Calling `dict` mutators directly on a subclass instance bypasses these invariants and is outside the API contract.

The guard covers the first hash or equality callback in `pop()` and exact-type `setdefault()`. Subclass `setdefault()` dispatches through the subclass's containment, read, and write methods. `popitem()` selects its node inside the guard and uses its stored hash with the backing dict's known-hash get and delete functions. The strong value reference outlives the backing deletion and the order update. `popitem()` allocates its result tuple before the guard and node lookup. After the deletion, it releases the guard and transfers the owned key and value to the tuple. For ordinary `pop()` and `del`, the standard build uses `PyDict_Pop` with the query key. The free-threaded build deletes the canonical entry while holding the dictionary lock. The deletion uses the same atomic stores as CPython because dict reads can bypass the lock. The `rename_key()` path uses the same deletion helper. Both direct deletion paths notify dict watchers before removing the old entry. Watchers follow CPython’s read-only callback contract. During a rename, the deletion event follows the successful insertion event.

The ordered views are static subtypes of CPython’s dictionary views, following the standard library’s OrderedDict layout. They use the order list for iteration and inherit the native view operations and type relationships.

A single native in-place IdentitySet intersection computes and swaps storage under the same pair of locks. The old storage releases its references after the swap and after leaving the critical section. Multiple operands and arbitrary iterable updates can observe intervening changes.

The IdentityDict and IdentitySet tables compare key pointers and own references to live entries. Native identity scans borrow keys from the owner while no Python callbacks can run. When a scan probes a keys view, it looks directly in the owning identity table, including when the owner is an IdentityDict subclass. A key removed by an in-place difference or symmetric difference remains owned by the other operand until the native scan completes. In-place symmetric difference consumes arbitrary iterables into an identity table first, so Python iteration finishes before toggling starts and repeated identities toggle only once. The temporary releases its references after the result becomes visible. The items view still compares values through Python, so lookups take a strong value reference before comparison. Table replacement or clearing publishes the new state before releasing entries that may invoke finalizers. Tests exercise value finalizers, reentrant iterables and key callbacks, iterator invalidation and cycles, and randomized operation sequences against reference models.

Returned symmetric differences between native identity operands allocate the result before borrowing entries from either input. Probing and growing the result use pointer identity and raw table allocation. Neither input is mutated during these scans.

`IdentityDict` and `OrderedDict` item iterators own a result tuple. An iterator recycles that tuple only while it holds the sole reference. It publishes both new items, clears the cached hash, and restores GC tracking before releasing either old item, whose finalizer can reenter the iterator. `iteritems.h` uses CPython's private tuple helpers and the exported GC tracking function.

## Maintaining the C extensions

### Python version support

Keep the supported CPython versions together on `main` and ship one source distribution per collex release. A maintenance branch can serve an older collex release line if it needs separate fixes. Isolate Python-level compatibility in `_compat.py` and use version guards for public features that require a newer built-in. On 3.14 the package omits `FrozenCaseFoldDict` because its storage type, `frozendict`, first appears in 3.15.

`compat.h` selects the dictionary checks and argument parsers. The 3.14 keyword parser needs a static descriptor because CPython initializes and retains its keyword tuple. `iteritems.h` uses the available tuple constructor, which consumes both owned references even on failure. `ordered.h` adapts watcher notification and known-hash deletion. CPython 3.14 exports the deletion function that enters a critical section, while 3.15 also exports its lock-held variant.

When adding a minor version, check the dict, view and tuple layouts and verify that the extension actually imports on both ABIs. A declaration in an internal header does not guarantee that the runtime exports the symbol. Linux CI builds wheels from the source distribution on each pinned CPython version and runs the same wheels on both the build version and its initial `.0` release. Update the C version guard, package metadata, type checks, CI build and release matrix, and support documentation together.

### Function naming

- Use CPython slot names for slot implementations and public method names for Python method adapters. Prefixes identify the receiver or operands. `idsetlike_` covers `IdentitySet` and `IdentityDict.keys()`.
- Reserve `_impl` for method implementations separated from their argument-parsing or calling-convention adapters, following the Argument Clinic convention.
- Use `_internal` only when an independent native operation needs to be distinguished from a corresponding Python method.
- Prefer qualifiers such as `_key`, `_hashed`, `_slot`, `_node`, and `_multi` when they describe inputs, responsibilities, or preconditions.
- Use plain names for ordinary helpers. C linkage expresses visibility. Avoid stacking a generic suffix after a qualifier that already describes the operation.
- Preserve upstream CPython naming where it simplifies source synchronization.

### Implementation conventions

- Give distinct algorithms distinct entry points. Use flags for paths that share the same control flow. Keep argument parsing and slot acceptance rules near the Python adapters.
- Document storage preconditions, ownership, failure returns, and callbacks where they affect callers. Keep the owner and its storage alive while borrowing table entries. Complete allocations that may run GC before taking borrowed pointers and publish replacement storage before releasing references that may run finalizers.
- Match the C API signatures and return conventions at method and slot boundaries. Keep formatting edits local in files adapted from CPython.

### Test contracts

Tests marked `implementation` cover current fast paths, storage choices, or the safety requirements of those paths. They run by default, including in CI and native validation builds.

When changing a strategy, update the tests for the affected path and continue to verify the applicable performance and safety properties. Public behavior tests still apply. Review any proposed change to documented or intentionally supported observable behavior on its own merits.

On Linux, pass a source archive for either supported CPython version and a fresh build directory to `bash tools/check-native.sh`. Use a distinct directory per minor version and ABI because the script reuses an existing interpreter. The script builds a debug interpreter and runs the suite against both ordinary and ASan/UBSan-instrumented extension builds. The sanitizer run uses the system allocator and checks memory accesses and undefined behavior. Leak detection is disabled for that run. Pass `--disable-gil` as the third argument and use a separate build directory for the free-threaded debug run with CPython's required mimalloc allocator.
