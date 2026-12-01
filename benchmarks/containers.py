"""Measure timings, peak allocations, and shallow storage at several sizes."""

import argparse
import json
import platform
import tracemalloc
from collections import OrderedDict as NativeOrderedDict
from collections.abc import Callable, MutableMapping, MutableSet
from sys import getsizeof
from timeit import repeat

from collex import IdentityDict, IdentitySet, OrderedDict, SequenceProxy


def workloads(size: int) -> tuple[dict[str, Callable[[], object]], dict[str, int]]:
    keys = [object() for _ in range(size)]
    pairs = [(key, 0) for key in keys]
    mapping = IdentityDict(pairs)
    ordered = OrderedDict(pairs)
    native_ordered = NativeOrderedDict(pairs)
    large = IdentitySet(keys)
    small = IdentitySet(keys[:8])
    absent = IdentitySet(object() for _ in keys[:8])
    native_set = set(keys)
    native_small = set(keys[:8])
    views = mapping.keys()
    same_owner = mapping.keys()
    disjoint_keys = [object() for _ in keys]
    peers = {
        'full': IdentityDict.fromkeys(keys).keys(),
        'near': IdentityDict.fromkeys([*keys, object()]).keys(),
        'half': IdentityDict.fromkeys(keys[: size // 2] + disjoint_keys[size // 2 :]).keys(),
        'disjoint': IdentityDict.fromkeys(disjoint_keys).keys(),
    }
    sparse_mapping = IdentityDict.fromkeys(keys)
    for key in keys[: -max(1, size // 100)]:
        del sparse_mapping[key]
    sparse_view = sparse_mapping.keys()
    proxy = SequenceProxy(keys)
    anchor = keys[size // 2]
    temporary = object()

    def relative_update() -> None:
        ordered.insert_before(anchor, temporary, 0)
        del ordered[temporary]

    def mapping_churn(data: MutableMapping[object, int]) -> None:
        data[temporary] = 0
        del data[temporary]

    def set_churn(data: MutableSet[object]) -> None:
        data.add(temporary)
        data.remove(temporary)

    def move_to_end(data: OrderedDict[object, int] | NativeOrderedDict[object, int]) -> None:
        data.move_to_end(anchor, last=False)
        data.move_to_end(anchor)

    def update_from_view() -> IdentitySet[object]:
        result = IdentitySet()
        result.update(views)
        return result

    def update_overlapping_view() -> IdentitySet[object]:
        large.update(views)
        return large

    mappings = {
        'dict': dict(pairs),
        'IdentityDict': mapping,
        'ordered': ordered,
        'collections.OrderedDict': native_ordered,
    }
    sets = {'set': native_set, 'IdentitySet': large}
    operations: dict[str, Callable[[], object]] = {
        'ordered.insert_delete': relative_update,
        'ordered.move_to_end': lambda: move_to_end(ordered),
        'collections.OrderedDict.move_to_end': lambda: move_to_end(native_ordered),
        'identity.intersection_large_left': lambda: large & small,
        'identity.intersection_small_left': lambda: small & large,
        'set.intersection': lambda: native_set & native_small,
        'identity.intersection_keys': lambda: small & views,
        'identity.intersection_method': lambda: small.intersection(views),
        'identity.compare_keys': lambda: small <= views,
        'identity.disjoint_keys': lambda: views.isdisjoint(absent),
        'identity.difference_keys': lambda: small.difference(views),
        'identity.difference_sets': lambda: small - large,
        'identity.symmetric_difference': lambda: small ^ views,
        'identity.symmetric_difference_method': lambda: small.symmetric_difference(views),
        'identity.xor_same_mapping': lambda: views ^ same_owner,
        'identity.xor_sets': lambda: small ^ large,
        'identity.construct_from_view': lambda: IdentitySet(views),
        'identity.update_empty_from_view': update_from_view,
        'identity.update_overlapping_view': update_overlapping_view,
        'identity.construct_from_sparse_view': lambda: IdentitySet(sparse_view),
        'proxy.iterate': lambda: list(proxy),
        'proxy.index': lambda: proxy.index(keys[0]),
    }
    for name, peer in peers.items():
        operations[f'identity.xor_set_view_{name}'] = lambda peer=peer: large ^ peer
        operations[f'identity.xor_view_view_{name}'] = lambda peer=peer: views ^ peer
    for name, data in mappings.items():
        factory = type(data)
        operations[f'{name}.construct'] = lambda factory=factory: factory(pairs)
        operations[f'{name}.lookup'] = lambda data=data: data[anchor]
        operations[f'{name}.keys'] = lambda data=data: list(data)
        operations[f'{name}.items'] = lambda data=data: list(data.items())
        operations[f'{name}.set_delete'] = lambda data=data: mapping_churn(data)
    for name, data in sets.items():
        factory = type(data)
        operations[f'{name}.construct'] = lambda factory=factory: factory(keys)
        operations[f'{name}.contains'] = lambda data=data: anchor in data
        operations[f'{name}.iter'] = lambda data=data: list(data)
        operations[f'{name}.add_remove'] = lambda data=data: set_churn(data)
    storage = {name: getsizeof(data) for name, data in (mappings | sets).items()}
    return operations, storage


def measure(operation: Callable[[], object], number: int, rounds: int) -> dict[str, float | int]:
    duration = min(repeat(operation, number=number, repeat=rounds))
    tracemalloc.start()
    try:
        result = operation()
        _, peak = tracemalloc.get_traced_memory()
    finally:
        tracemalloc.stop()
    metrics = {'ns_per_call': round(duration * 1e9 / number), 'peak_bytes': peak}
    if isinstance(result, IdentitySet):
        metrics['result_storage_bytes'] = getsizeof(result)
    return metrics


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--size', action='append', type=int, help='workload size, repeatable')
    parser.add_argument('--number', default=100, type=int)
    parser.add_argument('--rounds', default=5, type=int)
    args = parser.parse_args()
    sizes = args.size or [100, 1000, 10_000, 100_000]
    if min(*sizes, args.number, args.rounds) < 1:
        parser.error('size, number, and rounds must be positive')
    results = {}
    for size in sizes:
        operations, storage = workloads(size)
        results[size] = {
            'storage_bytes': storage,
            'operations': {
                name: measure(operation, args.number, args.rounds)
                for name, operation in operations.items()
            },
        }
    print(
        json.dumps(
            {
                'python': platform.python_version(),
                'platform': platform.platform(),
                'number': args.number,
                'rounds': args.rounds,
                'results': results,
            },
            indent=2,
        )
    )


if __name__ == '__main__':
    main()
