# Public API and complexity

Hash-table operations below assume ordinary hash distribution. Scan costs depend on the storage traversed, which can include deleted slots. Construction and insertion costs are amortized.

## Implementation details

Concrete internal iterator and view types, storage layouts and capacities, intermediate allocations, object reuse, and reference counts are implementation details. The fast paths and the number and order of internal protocol calls may change. An operation may access native storage directly. Explicit API guarantees take precedence, including results and public return types, ordering, identity and normalization, read-only behavior, complexity, and subclass, callback, iteration, and serialization semantics.

## Ordered and derived-key mappings

`OrderedDict` implements the `dict` interface with order-aware iteration and `popitem(last=True)`. `insert_before(anchor, key, value)` and `insert_after(anchor, key, value)` require a new key and an existing anchor. `move_before(key, anchor)`, `move_after(key, anchor)`, and `swap(first, second)` reorder existing entries. `peek_before(anchor, default)` and `peek_after(anchor, default)` return adjacent keys. If the anchor or requested neighbor is missing, they return the supplied default or raise `KeyError` when it is omitted. Both arguments are positional-only. `next(iter(mapping))` and `next(reversed(mapping))` give endpoints or raise `StopIteration` when empty. Lookup and endpoint retrieval take expected constant time. Neighbor lookup and relative positioning take expected amortized constant time across mutations. Key iteration takes linear time. Call the ordered mutators on the instance. Calling `dict` mutators directly is outside the API contract.

`OrderedDict.rename_key(old, new)` preserves the entry's value and position. It raises `KeyError` if `old` is missing or `new` identifies a different entry. If both keys identify the same entry, it leaves the existing key in place. Renaming takes expected amortized constant time and invalidates active iterators when the key changes.

`KeyedDict(other=(), *, key=...)` derives a key from each stored value. `KeyedOrderedDict` has the same constructor and adds navigation and reordering. Its relative insert methods take `(anchor, value)` and derive the new key. Both expose a live, read-only `.mapping` view that reflects the stored keys, values, and their order. The projection cost is in addition to the mapping operation.

## Identity containers

Identity key and member lookups use object identity without calling the object's `__hash__` or `__eq__`.

An inherited `IdentityDict.copy()`, shallow copy via `copy.copy()`, or mapping union preserves the subclass and shallow references to its ordinary instance attributes and slots, including read-only slots.

`IdentityDict` accepts mappings and key/value pairs, preserves insertion order, and treats distinct objects as different keys even if they compare equal. Its live, reversible `keys()`, `items()`, and `values()` views expose a read-only `.mapping`. The keys view supports set operations with iterable operands and returns `IdentitySet`. Items match keys by identity and values by equality. Items-view set operations return Python sets, so elements that appear in the result must be hashable. Difference and symmetric difference take a shallow snapshot of the left items view before consuming the other operand. Items-view comparisons are defined between IdentityDict items views.

Pickling a forward or reverse IdentityDict iterator saves its remaining elements without advancing it. This also applies to iterators over its views.

`IdentitySet` accepts any iterable and deduplicates by identity. Its binary operators accept identity sets, identity keys views, and native sets on the right. The reflected slots on IdentitySet and IdentityDict accept their respective identity container on the left and use the original operand order. Named operations accept arbitrary iterables. Rich comparisons support `IdentitySet` and identity keys views. Failed lookups, insertion, and removal take expected constant time. In-place symmetric difference consumes a general iterable before updating the receiver. Each distinct identity participates once.

For an identity set or identity keys view `A`, let `s(A)` be its storage scan size. This can exceed `len(A)` because of past deletions or unused capacity. Construction and update from an identity keys view take expected amortized `O(1 + s(A))` time for the input view, amortizing any growth of the destination.

For two native identity operands `A` and `B`, intersection and `isdisjoint()` take expected `O(1 + min(s(A), s(B)))` time. A returned difference takes expected `O(1 + s(A))` time for left operand `A`, and a returned symmetric difference takes expected `O(1 + s(A) + s(B))` time. For returned difference and symmetric difference, space scales with the number of output members. An in-place difference between distinct native identity operands uses expected `O(1 + min(s(A), s(B)))` time for member matching, with any receiver storage compaction in addition. Symmetric difference of a set with itself or of two keys views of the same mapping returns an independent empty set in constant time.

## Case-folded containers

On CPython 3.14, `collex` and `collex.casefold` omit `FrozenCaseFoldDict`.
The references to `FrozenCaseFoldDict` and the built-in `frozendict` below apply
to CPython 3.15. `CaseFoldMapping`, `CaseFoldDict`, `CaseFoldSet`, and
`FrozenCaseFoldSet` are available on both versions.

`CaseFoldMapping[VT]` is the common read-only interface for `CaseFoldDict[VT]` and `FrozenCaseFoldDict[VT]`. It extends `collections.abc.Mapping[str, VT]` and is covariant in the value type `VT`. Use it in annotations or in an unparameterized `isinstance(obj, CaseFoldMapping)` check. The underlying mapping can still change.

To implement a custom mapping, supply the abstract `.casefolded` property. It must return a read-only `Mapping[str, VT]` with already folded keys and ordinary case-sensitive lookup. If the contents can change, keep the mapping and its views live. The base class supplies folded lookups, iteration over normalized keys, comparisons and views. Comparing against a custom implementation can take linear extra space to preserve the order of value comparisons.

`CaseFoldMapping` and its default views support forward iteration. Each view exposes a live, read-only `.mapping` with case-folded lookups, typed as `Mapping[str, VT]`. For `CaseFoldDict` and `FrozenCaseFoldDict`, the dictionary, its three views and their `.mapping` proxies also support `reversed()`. They iterate in reverse insertion order without copying the entries.

```python
from collections.abc import Iterable

from collex import CaseFoldMapping, MappingProxy


class ColumnIndex(CaseFoldMapping[int]):
    def __init__(self, names: Iterable[str]) -> None:
        self._columns = {name.casefold(): i for i, name in enumerate(names)}

    @property
    def casefolded(self) -> MappingProxy[str, int]:
        return MappingProxy(self._columns)


columns = ColumnIndex(['ID', 'Straße'])
assert columns['STRASSE'] == 1
assert 'STRASSE' not in columns.casefolded
```

`CaseFoldDict`, `FrozenCaseFoldDict`, `CaseFoldSet`, and `FrozenCaseFoldSet` normalize string keys or members with `str.casefold()`. Comparisons within the CaseFold mapping or set family use both operands' normalized storage. Like `OrderedDict`, these containers also recognize their native counterparts and subclasses. The mapping compares with `dict` and `frozendict`, while the set compares with `set` and `frozenset`. Native operands keep their own keys or members, so `CaseFoldDict(A=1) == {'a': 1}` and `CaseFoldSet(['A']) == {'a'}`. Neither matches its uppercase counterpart.

Keeping native keys and members intact avoids collapsing distinct inputs during comparison. A frozen CaseFold container and a native frozen container with matching stored data have the same hash.

CaseFold keys views and CaseFold sets share comparison rules. They also compare directly with native keys views from `dict` and `frozendict`, using the keys as stored. CaseFold items views follow the native items view's rules for comparison. They compare stored key/value pairs with other CaseFold items views, native keys and items views, and native sets. Only two-element tuples match entries. Membership folds the queried key, while comparisons and set operations use stored keys. Comparisons between items views can handle unhashable values, just as native items views can.

For other operands, comparison returns `NotImplemented` so a custom mapping or set can apply its own comparison rules. For example, an ABC set using the default comparison can match an uppercase member through a CaseFold set's membership test. Use `.casefolded` to pass the normalized storage to standard mapping or set comparisons.

Mutable containers return a live proxy from `.casefolded`. The frozen mapping and set return a `frozendict` and `frozenset`, respectively. Frozen maps take shallow snapshots and are hashable when their values are hashable. A lookup performs normalization followed by a hash-table probe. Set algebra operators normalize ordinary operands and use the normalized members of CaseFold operands.

`FrozenCaseFoldDict(source)` returns `source` itself when `type(source) is FrozenCaseFoldDict`. The constructor creates a new instance if you pass keyword entries or if either the source or the target type is a subclass.

For mutable CaseFold containers, `copy.copy()` creates independent membership and preserves shallow references to stored values and ordinary subclass state.

## Proxies

`SequenceProxy`, `SetProxy`, and `MappingProxy` provide live read-only interfaces over their sources and follow the iteration protocol and order of their sources.

The source can be passed positionally or by keyword as `SequenceProxy(sequence=...)`, `SetProxy(set=...)`, or `MappingProxy(mapping=...)`.

| Proxy | Forwarded binary operators | Rejected augmented assignments with the proxy on the left |
| --- | --- | --- |
| `SequenceProxy` | `+`, `*` | `+=`, `*=` |
| `SetProxy` | `\|`, `&`, `-`, `^` | `\|=`, `&=`, `-=`, `^=` |
| `MappingProxy` | `\|` | `\|=` |

The binary operators in the table unwrap one layer from each proxy operand of the corresponding type and return the delegated operation's result. The rejected assignments raise `TypeError`. `SequenceProxy` and `SetProxy` delegate comparisons to the wrapped receiver with the other operand as supplied. Both delegate `str()` and `hash()` to the source. A proxy over a hashable tuple or frozenset has the same hash as its source, and hashing a proxy over a list or set raises `TypeError`. Both retain the supplied source when wrapping another proxy and show each layer in `repr()`. `SequenceProxy` also delegates indexing and search methods. `SetProxy` unwraps one layer from the other operand for `isdisjoint()`. `MappingProxy` is the standard library's `types.MappingProxyType`.

The wrappers share references to the source and its contents. They provide no security isolation. A delegated operation or iterator can expose objects held by the backing container.
