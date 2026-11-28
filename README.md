# collex

Containers for CPython 3.15 and newer.

- `OrderedDict` supports inserting and moving entries relative to existing keys.
- `IdentityDict` and `IdentitySet` compare objects by identity and accept unhashable objects.
- `KeyedDict` and `KeyedOrderedDict` derive keys from values.
- `CaseFoldDict`, `FrozenCaseFoldDict`, and `FrozenCaseFoldSet` support Unicode case-folded lookups.
- `SequenceProxy`, `SetProxy`, and `MappingProxy` provide live read-only views of their backing containers.

`IdentityDict` embeds CPython's `PyDictObject` and uses a compact insertion-ordered
identity table. Probing compares object pointers directly. The table owns
references to both keys and values, and its views iterate the entries in place.

`IdentitySet` embeds CPython's `PySetObject` and stores members in its `setentry`
slots. Probing compares object pointers directly.
Iteration order is unspecified, and `pop()` removes an arbitrary member.
Set operators take identity sets, sets, and frozensets. The named set operations accept any
iterable, with membership matched by identity. Set equality is defined
between identity sets.

A new `OrderedDict` entry normally goes at the end. Use
`insert_before(anchor, key, value)` or `insert_after(anchor, key, value)` to choose
its position. These methods require
an existing anchor and a new key. Use `move_before(key, anchor)`,
`move_after(key, anchor)`, or `move_to_end(key, last=False)` to reposition an
existing entry. The vendored implementation is based on CPython 3.15.2's
`Objects/odictobject.c`. It is a `dict` subtype and uses an independent hash
index to find linked-list nodes. Relative positioning takes expected constant
time, with amortized constant-time insertion.

With `KeyedOrderedDict`, pass only the value after the anchor when inserting.
The key comes from the configured projection.

Mapping views stay live, support reverse iteration, and expose a read-only
`.mapping` attribute. Keys and items support set comparisons and operations.
`IdentityDict.keys()` compares with other identity keys views and `IdentitySet`.
Its set operations match objects by identity and return `IdentitySet`, including
when keys are unhashable. `IdentityDict.items()` matches keys by identity and
values by equality. Its set operations return Python sets of hashable pairs.

`SetProxy` delegates set operators and comparisons to its backing set.
Results have the type and semantics supplied by the operands. The proxies
retain their backing containers and reflect changes to them. Views are
shallow, so values are shared with their source.

To build from source, install a C compiler compatible with your CPython distribution.
For local development, run `uv sync --frozen` and `uv run pytest`. The editable
install keeps compiled extensions under `build/`. After changing C sources or
adding package files, rerun `uv sync --frozen --reinstall-package collex`.

Build a wheel and source distribution with `uv build --out-dir build/dist`.
