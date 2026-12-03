# Public API and complexity

Hash-table operations below assume ordinary hash distribution. Scan costs depend on the storage traversed, which can include deleted slots. Construction and insertion costs are amortized.

## Ordered and derived-key mappings

`OrderedDict` implements the `dict` interface with order-aware iteration and `popitem(last=True)`. `insert_before(anchor, key, value)` and `insert_after(anchor, key, value)` require a new key and an existing anchor. `move_before(key, anchor)`, `move_after(key, anchor)`, and `swap(first, second)` reorder existing entries. `peek_before(anchor, default)` and `peek_after(anchor, default)` return adjacent keys. If the anchor or requested neighbor is missing, they return the supplied default or raise `KeyError` when it is omitted. Both arguments are positional-only. `next(iter(mapping))` and `next(reversed(mapping))` give endpoints or raise `StopIteration` when empty. Lookup and endpoint retrieval take expected constant time. Neighbor lookup and relative positioning take expected amortized constant time across mutations. The first node lookup after the backing dictionary resizes may rebuild the node index in linear time. Key iteration scans the linked list in linear time. Ordered mutators must be called on the instance so the underlying dict and linked list stay synchronized.

`OrderedDict.rename_key(old, new)` preserves the entry's value and position. It raises `KeyError` if `old` is missing or `new` identifies a different entry. If both keys identify the same entry, it leaves the existing key in place. Renaming takes expected amortized constant time and invalidates active iterators when the key changes.

`KeyedDict(other=(), *, key=...)` derives a key from each stored value. `KeyedOrderedDict` has the same constructor and adds navigation and reordering. Its relative insert methods take `(anchor, value)` and derive the new key. Both expose a live, read-only `.mapping` view that reflects the stored keys, values, and their order. The projection cost is in addition to the mapping operation.

## Identity containers

An inherited `IdentityDict.copy()`, shallow copy via `copy.copy()`, or mapping union preserves the subclass and shallow references to its ordinary instance attributes and slots. The copy restores slots through the descriptor protocol, bypassing the subclass's `__setattr__`.

`IdentityDict` accepts mappings and key/value pairs, preserves insertion order, and treats distinct objects as different keys even if they compare equal. Its live, reversible `keys()`, `items()`, and `values()` views expose a read-only `.mapping`. The keys view supports set operations with iterable operands and returns `IdentitySet`. Items match keys by identity and values by equality. Items-view set operations return Python sets, so elements that appear in the result must be hashable. Difference and symmetric difference take a shallow snapshot of the left items view before consuming the other operand. Items-view comparisons are defined between IdentityDict items views.

`IdentitySet` accepts any iterable and deduplicates by identity. Construction and update from identity keys views scan their stored entries directly. Its binary operators accept identity sets, identity keys views, and native sets on the right. The reflected slots on IdentitySet and IdentityDict accept their respective identity container on the left and use the original operand order. Named operations accept arbitrary iterables. Rich comparisons support `IdentitySet` and identity keys views. Failed lookups, insertion, and removal take expected constant time. Intersections and `isdisjoint()` between identity containers scan the operand with fewer stored positions and probe the other. Returned differences between identity containers scan the left operand and allocate only the result. In-place difference can scan the cheaper side. A symmetric difference between an identity set and a keys view allocates only the result, in either operand order. In-place symmetric difference streams native identity operands and deduplicates a general iterable before updating the receiver.

Symmetric difference between native identity operands scans the two storages and allocates only the returned set. It reserves space for at least the difference between the two live element counts. It returns a fresh empty set in constant time when the operands are the same set or two keys views of the same mapping.

Construction and update from a native keys view into an unused set table reserve space from the number of live keys. The scan still visits the stored entries, including positions left by deletions.

## Case-folded containers

`CaseFoldDict`, `FrozenCaseFoldDict`, `CaseFoldSet`, and `FrozenCaseFoldSet` normalize string keys or members with `str.casefold()`. Compare matching CaseFold containers directly, or use `.casefolded` for ordinary comparisons against their normalized storage. Mutable containers return a live proxy, while the frozen mapping and set return a `frozendict` and `frozenset`, respectively. Frozen maps take shallow snapshots and are hashable when their values are hashable. A lookup performs normalization followed by a hash-table probe. Set operators normalize ordinary operands and reuse normalized storage for CaseFold operands.

## Proxies

`SequenceProxy`, `SetProxy`, and `MappingProxy` provide live read-only interfaces over their sources and delegate iteration to the backing object.

The source can be passed positionally or by keyword as `SequenceProxy(sequence=...)`, `SetProxy(collection=...)`, or `MappingProxy(mapping=...)`.

`SetProxy` requires an explicit membership operation through `sq_contains`, which Python classes provide by defining `__contains__`. The constructor accepts sets, ranges, mappings, and sources that support membership alone. A proxy over a dictionary iterates and tests membership by key. The proxy preserves the source's ordering and repeated values, if any. Iteration, length, and set operators depend on the source's corresponding operations.

| Proxy | Forwarded binary operators | Rejected augmented assignments with the proxy on the left |
| --- | --- | --- |
| `SequenceProxy` | `+`, `*` | `+=`, `*=` |
| `SetProxy` | `\|`, `&`, `-`, `^` | `\|=`, `&=`, `-=`, `^=` |
| `MappingProxy` | `\|` | `\|=` |

The binary operators in the table unwrap one layer from each proxy operand of the corresponding type and return the delegated operation's result. The rejected assignments raise `TypeError`. `SequenceProxy` and `SetProxy` delegate comparisons to the wrapped receiver with the other operand as supplied. Both retain the supplied source when wrapping another proxy and show each layer in `repr()`. `SequenceProxy` also delegates indexing, search methods, and hashing. For example, a proxy over a hashable tuple has the same hash as the tuple, and hashing a proxy over a list raises `TypeError`. `SetProxy` unwraps one layer from the other operand for `isdisjoint()`. `MappingProxy` is the standard library's `types.MappingProxyType`.

The wrappers share references to the source and its contents. They provide no security isolation. A delegated operation or iterator can expose objects held by the backing container.
