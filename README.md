# collex

Containers for CPython 3.15 with the GIL enabled. The development interpreter is
CPython 3.15.2. Free-threaded CPython and subinterpreters are unsupported.
The native extensions depend on CPython layouts and are built per minor version.

- `OrderedDict` supports inserting and moving entries relative to existing keys.
- `IdentityDict` and `IdentitySet` compare objects by identity and accept unhashable objects.
- `KeyedDict` and `KeyedOrderedDict` derive keys from values.
- `CaseFoldDict`, `FrozenCaseFoldDict`, `CaseFoldSet`, and `FrozenCaseFoldSet` support Unicode case-folded lookups.
- `SequenceProxy`, `SetProxy`, and `MappingProxy` provide live read-only views of their backing containers.

`IdentityDict` uses a compact insertion-ordered identity table. Probing
compares object pointers directly. The table owns references to both keys and
values, and its views iterate the entries in place.

`IdentitySet` stores one object pointer per table slot and derives the hash
from that pointer. Probing compares object pointers directly.
Iteration order is unspecified, and `pop()` removes an arbitrary member.
Set operators take identity sets, identity keys views, sets, and frozensets on
the right. The named set operations accept any iterable, with membership matched
by identity. Comparisons support identity sets and identity keys views. Intersection
and `isdisjoint()` between identity containers scan the cheaper table where
both operands expose identity membership.

A new `OrderedDict` entry normally goes at the end. Use
`insert_before(anchor, key, value)` or `insert_after(anchor, key, value)` to choose
its position. These methods require
an existing anchor and a new key. Use `move_before(key, anchor)`,
`move_after(key, anchor)`, or `move_to_end(key, last=False)` to reposition an
existing entry. The vendored implementation is based on CPython 3.15.2's
`Objects/odictobject.c`. It is a `dict` subtype and uses an independent hash
index to find linked-list nodes. Relative positioning takes expected constant
time, with amortized constant-time insertion.

`peek_before(anchor)` and `peek_after(anchor)` return the adjacent key. They
raise `KeyError` when the anchor or neighbor is missing. `swap(first, second)`
exchanges the positions of two existing keys. These operations take expected
constant time. Use `next(iter(mapping))` and `next(reversed(mapping))` for the
first and last keys.
Use the ordered mapping's methods to mutate it. Explicit calls such as
`dict.__setitem__(ordered, key, value)` bypass the linked-list index and are
unsupported.

With `KeyedOrderedDict`, pass only the value after the anchor when inserting.
The key comes from the configured projection.

Mapping views stay live, support reverse iteration, and expose a read-only
`.mapping` attribute. Keys and items support set comparisons and operations.
`IdentityDict.keys()` compares with other identity keys views and `IdentitySet`.
Its set operations match objects by identity and return `IdentitySet`, including
when keys are unhashable. `IdentityDict.items()` matches keys by identity and
values by equality. Its set operations return Python sets of hashable pairs.
Its comparisons support other identity items views.

The `.casefolded` property gives direct access to canonical keys or members
without folding lookups again. Mutable containers expose live read-only proxies.
Frozen containers expose their immutable `frozendict` or `frozenset` storage.

`SetProxy` delegates set operators and comparisons to its backing set.
Results have the type and semantics supplied by the operands. The proxies
retain their backing containers and reflect changes to them. Views are
shallow, so values are shared with their source. **Proxies do not provide
security isolation.** Pass a suitable copy or snapshot across trust boundaries.

See the [public API and complexity reference](docs/api.md) for operation semantics.

To build from source, install a C compiler compatible with your CPython distribution.
For local development, run `uv sync --frozen` and `uv run pytest`. The editable
install keeps compiled extensions under `build/`. After changing C sources or
adding package files, rerun `uv sync --frozen --reinstall-package collex`.

Build a wheel and source distribution with `uv build --out-dir build/dist`.
Run the [container benchmarks](docs/benchmarks.md) with `uv run python benchmarks/containers.py`.
Linux CI also runs the tests on CPython debug and against native extensions
built with ASan and UBSan.
See [native safety and validation](docs/native-safety.md) for the assumptions
behind the C implementations and the local validation command.
