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

## Benchmarks

collex 0.1.1 on CPython 3.15.2, Linux x86-64 under WSL2, with GCC 12.2.0
(`-O2`) and one pinned logical CPU. Both implementations receive the same prebuilt objects.
Identity containers use object identity, while `dict` and `set` use equality.
Ratios divide the displayed collex value by its standard-library reference.
A ratio below 1.00× means less time or storage.

### Time per call at 10,000 entries

Each value is the mean time per call in the fastest of five rounds of 30 calls.
Iteration exhausts an explicit iterator with `deque(iterator, maxlen=0)`.

| collex type | Standard-library reference | Operation | Reference | collex | collex / reference |
| --- | --- | --- | ---: | ---: | ---: |
| `IdentityDict` | `dict` | Construct from pairs | 131 µs | 188 µs | 1.44× |
| `IdentityDict` | `dict` | Key lookup | 27 ns | 29 ns | 1.07× |
| `IdentityDict` | `dict` | Iterate keys | 52 µs | 44 µs | 0.85× |
| `IdentityDict` | `dict` | Iterate items | 40 µs | 106 µs | 2.65× |
| `IdentitySet` | `set` | Construct from a list | 68 µs | 96 µs | 1.41× |
| `IdentitySet` | `set` | Membership test | 27 ns | 25 ns | 0.93× |
| `IdentitySet` | `set` | Iterate members | 28 µs | 32 µs | 1.14× |
| `OrderedDict` | `collections.OrderedDict` | Construct from pairs | 428 µs | 315 µs | 0.74× |
| `OrderedDict` | `collections.OrderedDict` | Move key to front and back | 82 ns | 94 ns | 1.15× |
| `OrderedDict` | `collections.OrderedDict` | Iterate keys | 78 µs | 25 µs | 0.32× |

### Shallow storage in bytes

`sys.getsizeof()` measures each populated container and excludes referenced keys
and values. Each collex cell includes its ratio to the matching reference in the row above.

| Container | 1,000 entries | 10,000 entries | 100,000 entries |
| --- | ---: | ---: | ---: |
| `dict` | 36,952 | 294,992 | 5,242,960 |
| `IdentityDict` | 26,016 (0.70×) | 207,600 (0.70×) | 3,844,848 (0.73×) |
| `set` | 32,984 | 524,504 | 4,194,520 |
| `IdentitySet` | 16,528 (0.50×) | 262,288 (0.50×) | 2,097,296 (0.50×) |
| `collections.OrderedDict` | 85,400 | 746,128 | 10,540,176 |
| `collex.OrderedDict` | 85,416 (1.00×) | 877,216 (1.18×) | 10,540,192 (1.00×) |

Run the benchmark from the source tree.

```sh
uv run python benchmarks/containers.py --size 1000 --size 10000 --size 100000 --number 30 --rounds 5
```

See the [benchmark notes](docs/benchmarks.md) for additional workloads and historical results.

## Development

To build from source, install a C compiler compatible with your CPython distribution.
For local development, run `uv sync --frozen` and `uv run pytest`. The editable
install keeps compiled extensions under `build/`. After changing C sources or
adding package files, rerun `uv sync --frozen --reinstall-package collex`.

Build a wheel and source distribution with `uv build --out-dir build/dist`.
Linux CI also runs the tests on CPython debug and against native extensions
built with ASan and UBSan.
See [native safety and validation](docs/native-safety.md) for the assumptions
behind the C implementations and the local validation command.
