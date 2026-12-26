# collex

Containers for standard and free-threaded CPython 3.14 and 3.15. Support is limited to
the main interpreter. Importing `collex` on free-threaded CPython
keeps the GIL disabled. Both versions share one source distribution.
The native extensions use CPython layouts, so each platform gets separate wheels
for `cp314-cp314`, `cp314-cp314t`, `cp315-cp315`, and `cp315-cp315t`.

`FrozenCaseFoldDict` requires the built-in `frozendict` introduced in Python 3.15.
All other public types, including `FrozenCaseFoldSet`, are available on both versions.

Native containers synchronize access to their storage. Iteration over a changing
container can raise `RuntimeError`. Use application-level locking when operations
need to run together or a traversal needs a stable view. An `OrderedDict` mutation
can raise `RuntimeError` if another mutation is suspended in a key callback.

## Usage

### Ordered dictionaries

```python
from collex import OrderedDict

route = OrderedDict([('start', 0), ('summit', 3)])
route.insert_after('start', 'bridge', 1)  # Existing anchor, new key, value.
route.insert_before('summit', 'camp', 2)
route.move_before('camp', 'bridge')  # Existing key, then anchor.
route.swap('camp', 'bridge')
assert route.peek_after('bridge') == 'camp'
assert route.peek_before('bridge') == 'start'
assert next(iter(route)) == 'start'
assert next(reversed(route)) == 'summit'

route['finish'] = 4  # Assignment appends a new key.
# Use the mapping's own mutators to keep the order index in sync.
```

### Identity dictionaries and sets

```python
from collex import IdentityDict, IdentitySet

first, second = [1], [1]  # Equal, distinct, and unhashable.
labels = IdentityDict([(first, 'first'), (second, 'second')])
assert len(labels) == 2
assert [1] not in labels  # Matches by identity.

keys = labels.keys()  # Live view of the keys.
assert keys & IdentitySet([first]) == IdentitySet([first])
assert keys.mapping[first] == 'first'  # Read-only view of the mapping.
del labels[second]
assert second not in keys

members = IdentitySet([first, second, first])
assert len(members) == 2  # Repeated references count once.
assert members.intersection([second, second]) == IdentitySet([second])
assert members.pop() in IdentitySet([first, second])  # An arbitrary member.
```

### Derived keys

```python
from collex import KeyedDict, KeyedOrderedDict

files = KeyedDict(['map.bin'], key=str.upper)
assert files['MAP.BIN'] == 'map.bin'

route = KeyedOrderedDict(['start', 'summit'], key=str.upper)
route.insert_after('START', 'camp')  # The projection derives 'CAMP'.
assert list(route) == ['START', 'CAMP', 'SUMMIT']
assert route.mapping['CAMP'] == 'camp'  # Live, read-only view.
```

### Case-folded keys and members

```python
from collex import CaseFoldDict, CaseFoldMapping, CaseFoldSet, FrozenCaseFoldSet


def lookup(labels: CaseFoldMapping[int], name: str) -> int:
    return labels[name]


labels = CaseFoldDict({'Straße': 1})
assert lookup(labels, 'STRASSE') == 1
folded = labels.casefolded  # Live, read-only canonical keys.
labels['CAFÉ'] = 2
assert folded['café'] == 2

members = CaseFoldSet(['Straße'])
assert 'STRASSE' in members
assert 'strasse' in members.casefolded  # Canonical member lookup.

frozen_members = FrozenCaseFoldSet(members)
assert isinstance(frozen_members.casefolded, frozenset)
```

On Python 3.15, use `FrozenCaseFoldDict` for a shallow snapshot of a mapping.

```python
from collex import FrozenCaseFoldDict

frozen_labels = FrozenCaseFoldDict({'Straße': 1})
assert frozen_labels['STRASSE'] == 1
assert isinstance(frozen_labels.casefolded, frozendict)
```

### Read-only proxies

```python
from collex import MappingProxy, SequenceProxy, SetProxy

steps = ['start']
steps_view = SequenceProxy(steps)
steps.append('camp')  # Changes are visible through the view.
assert steps_view[-1] == 'camp'

members = {'start'}
members_view = SetProxy(members)
assert members_view | {'camp'} == {'start', 'camp'}  # Uses the wrapped set operation.

route = {'steps': steps}
route_view = MappingProxy(route)
assert route_view['steps'] is steps  # A shallow view shares nested objects.
# For security isolation, pass a suitable copy or snapshot across trust boundaries.
```

See the [public API and complexity reference](docs/api.md) for operation semantics.

## Benchmarks

Development builds on CPython 3.15.2, Linux x86-64 under WSL2, with GCC 12.2.0
or 15.2.0 (`-O2`) and one pinned logical CPU. Both implementations receive the same prebuilt objects.
Identity containers use object identity, while `dict` and `set` use equality.
Ratios divide the displayed collex value by its standard-library reference.
A ratio below 1.00× means less time or storage.

### Time per call at 10,000 entries

Each value is the mean time per call in the fastest of five rounds of 30 calls.
Iteration exhausts an explicit iterator with `deque(iterator, maxlen=0)`.

| collex type | Standard-library reference | Operation | Reference | collex | Ratio |
| --- | --- | --- | ---: | ---: | ---: |
| `IdentityDict` | `dict` | Construct from pairs | 136.1 µs | 139.3 µs | 1.02× |
| `IdentityDict` | `dict` | Key lookup | 28 ns | 29 ns | 1.04× |
| `IdentityDict` | `dict` | Iterate keys | 34.2 µs | 29.1 µs | 0.85× |
| `IdentityDict` | `dict` | Iterate items | 38.5 µs | 35.9 µs | 0.93× |
| `IdentitySet` | `set` | Construct from a list | 73.7 µs | 73.2 µs | 0.99× |
| `IdentitySet` | `set` | Membership test | 27 ns | 26 ns | 0.96× |
| `IdentitySet` | `set` | Iterate members | 27.8 µs | 30.9 µs | 1.11× |
| `OrderedDict` | `collections.OrderedDict` | Construct from pairs | 431.9 µs | 356.9 µs | 0.83× |
| `OrderedDict` | `collections.OrderedDict` | Move key to front and back | 79 ns | 79 ns | 1.00× |
| `OrderedDict` | `collections.OrderedDict` | Iterate keys | 76.8 µs | 23.0 µs | 0.30× |
| `OrderedDict` | `collections.OrderedDict` | Iterate items | 121.7 µs | 79.1 µs | 0.65× |

The OrderedDict construction, move, and key iteration rows use `d86a361` with GCC 15.2. See the
[paired OrderedDict measurements](docs/benchmarks.md#ordereddict-packed-mutation-state) and
[item tuple reuse measurements](docs/benchmarks.md#item-tuple-reuse).
Set iteration varies with member type and build. See the
[paired set measurements](docs/benchmarks.md#identityset-iteration).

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
| `collex.OrderedDict` | 85,400 (1.00×) | 746,128 (1.00×) | 10,540,176 (1.00×) |

Run the benchmark from the source tree.

```sh
uv run python benchmarks/containers.py --size 1000 --size 10000 --size 100000 --number 30 --rounds 5
uv run python benchmarks/containers.py --identity-construct --size 10000
```

See the [benchmark notes](docs/benchmarks.md) for additional workloads and historical results.

## Development

To build from source, install a C compiler compatible with your CPython distribution.
For local development, run `uv sync --frozen` and `uv run pytest`. The editable
install keeps compiled extensions under `build/`. After changing C sources or
adding package files, rerun `uv sync --frozen --reinstall-package collex`.
The default interpreter is pinned in `.python-version`. To test another build in
an isolated environment, run `uv run --isolated --frozen --python 3.14t pytest`.
Use `3.14`, `3.14t`, `3.15`, or `3.15t` to select the runtime.

Build a wheel and source distribution with `uv build --out-dir build/dist`.
Linux CI runs both minor versions on standard and free-threaded debug builds.
It also tests extensions built with ASan and UBSan on the standard builds.
See [native safety and validation](docs/native-safety.md) for the assumptions
behind the C implementations and the local validation command.
