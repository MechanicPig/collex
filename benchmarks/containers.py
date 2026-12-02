"""Measure timings, peak allocations, and shallow storage at several sizes."""

import argparse
import json
import platform
import tracemalloc
from collections import OrderedDict as NativeOrderedDict, deque
from collections.abc import Callable, Iterable, Iterator, MutableMapping, MutableSet
from sys import getsizeof
from time import perf_counter_ns
from timeit import Timer, repeat

from collex import IdentityDict, IdentitySet, OrderedDict, SequenceProxy


def consume(iterator: Iterator[object]) -> None:
    deque(iterator, maxlen=0)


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

    def move_relative() -> None:
        ordered.move_before(anchor, keys[0])
        if size > 1:
            ordered.move_after(anchor, keys[size // 2 - 1])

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
        result: IdentitySet[object] = IdentitySet()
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
        'ordered.move_relative': move_relative,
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
        'proxy.iterate': lambda: consume(iter(proxy)),
        'proxy.index': lambda: proxy.index(keys[0]),
    }
    for name, peer in peers.items():
        operations[f'identity.xor_set_view_{name}'] = lambda peer=peer: large ^ peer
        operations[f'identity.xor_view_view_{name}'] = lambda peer=peer: views ^ peer
    for name, data in mappings.items():
        factory = type(data)
        operations[f'{name}.construct'] = lambda factory=factory: factory(pairs)
        operations[f'{name}.lookup'] = lambda data=data: data[anchor]
        operations[f'{name}.keys'] = lambda data=data: consume(iter(data))
        operations[f'{name}.items'] = lambda data=data: consume(iter(data.items()))
        operations[f'{name}.set_delete'] = lambda data=data: mapping_churn(data)
    for name, data in sets.items():
        factory = type(data)
        operations[f'{name}.construct'] = lambda factory=factory: factory(keys)
        operations[f'{name}.contains'] = lambda data=data: anchor in data
        operations[f'{name}.iter'] = lambda data=data: consume(iter(data))
        operations[f'{name}.add_remove'] = lambda data=data: set_churn(data)
    storage = {name: getsizeof(data) for name, data in (mappings | sets).items()}
    return operations, storage


def measure(operation: Callable[[], object], number: int, rounds: int) -> dict[str, int]:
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


def measure_inplace_xor(
    prepare: Callable[[], IdentitySet[object]],
    other: Iterable[object],
    number: int,
    rounds: int,
) -> dict[str, int]:
    times: list[int] = []
    for _ in range(rounds):
        receivers = [prepare() for _ in range(number)]
        start = perf_counter_ns()
        for receiver in receivers:
            receiver.symmetric_difference_update(other)
        times.append(perf_counter_ns() - start)
        del receivers
        receiver = None

    receiver = prepare()
    initial_size = getsizeof(receiver)
    tracemalloc.start()
    try:
        receiver.symmetric_difference_update(other)
        _, peak = tracemalloc.get_traced_memory()
    finally:
        tracemalloc.stop()
    return {
        'ns_per_call': round(min(times) / number),
        'peak_bytes': peak,
        'initial_storage_bytes': initial_size,
        'result_storage_bytes': getsizeof(receiver),
    }


def inplace_xor_workloads(size: int, number: int, rounds: int) -> dict[str, dict[str, int]]:
    keys = [object() for _ in range(size)]
    absent = [object() for _ in range(size)]

    def populated() -> IdentitySet[object]:
        return IdentitySet(keys)

    def with_dummies() -> IdentitySet[object]:
        receiver = populated()
        for key in keys[(size + 1) // 2 :]:
            receiver.remove(key)
        return receiver

    def empty() -> IdentitySet[object]:
        return IdentitySet()

    scenarios = (
        ('hit', populated, keys),
        ('miss', populated, absent),
        ('miss_small', populated, absent[: max(1, size // 16)]),
        ('half', populated, keys[: size // 2] + absent[size // 2 :]),
        ('dummy', with_dummies, keys[(size + 1) // 2 :]),
        ('reserve', empty, absent),
    )
    results = {}
    for name, prepare, operand in scenarios:
        results[f'identity.ixor_set_{name}'] = measure_inplace_xor(
            prepare, IdentitySet(operand), number, rounds
        )
        results[f'identity.ixor_view_{name}'] = measure_inplace_xor(
            prepare, IdentityDict.fromkeys(operand).keys(), number, rounds
        )
    return results


class OrderedKey:
    def __init__(self, value: int, hash_value: int) -> None:
        self.value = value
        self.hash_value = hash_value

    def __hash__(self) -> int:
        return self.hash_value

    def __eq__(self, other: object) -> bool:
        return isinstance(other, OrderedKey) and self.value == other.value


def measure_ordered_mutation(
    prepare: Callable[[], OrderedDict[object, int]],
    mutate: Callable[[OrderedDict[object, int]], object],
    number: int,
    rounds: int,
) -> dict[str, int]:
    receivers: Iterator[OrderedDict[object, int]] = iter(())

    def setup() -> None:
        nonlocal receivers
        receivers = iter([prepare() for _ in range(number)])

    duration = min(Timer(lambda: mutate(next(receivers)), setup).repeat(rounds, number))
    receiver = prepare()
    initial_size = getsizeof(receiver)
    tracemalloc.start()
    try:
        mutate(receiver)
        _, peak = tracemalloc.get_traced_memory()
    finally:
        tracemalloc.stop()
    return {
        'ns_per_call': round(duration * 1e9 / number),
        'peak_bytes': peak,
        'initial_storage_bytes': initial_size,
        'result_storage_bytes': getsizeof(receiver),
    }


def ordered_mutation_workloads(size: int, number: int, rounds: int) -> dict[str, dict[str, int]]:
    regular = [(object(), 0) for _ in range(size)]
    anchor = regular[size // 2][0]
    results: dict[str, dict[str, int]] = {}
    for collisions in (False, True):
        keys = [OrderedKey(i, 42 if collisions else i) for i in range(9)]
        stored = keys[-1]
        query = OrderedKey(stored.value, stored.hash_value)
        prefix = [*regular, *((key, 0) for key in keys[:-1])]

        def populated() -> OrderedDict[object, int]:
            return OrderedDict([*prefix, (stored, 1)])

        def absent() -> OrderedDict[object, int]:
            return OrderedDict(prefix)

        def delete(mapping: OrderedDict[object, int]) -> None:
            del mapping[query]

        def delete_missing(mapping: OrderedDict[object, int]) -> None:
            try:
                del mapping[query]
            except KeyError:
                pass

        def append(mapping: OrderedDict[object, int]) -> None:
            mapping[query] = 1

        def relative_insert_delete(mapping: OrderedDict[object, int]) -> None:
            mapping.insert_before(anchor, query, 1)
            del mapping[query]

        workloads = (
            ('delete', populated, delete),
            ('delete_miss', absent, delete_missing),
            ('append', absent, append),
            ('relative_insert_delete', absent, relative_insert_delete),
            ('relative_move', populated, lambda mapping: mapping.move_before(stored, anchor)),
            ('pop', populated, lambda mapping: mapping.pop(query)),
            ('popitem', populated, lambda mapping: mapping.popitem()),
            ('setdefault_hit', populated, lambda mapping: mapping.setdefault(query, 2)),
            ('setdefault_miss', absent, lambda mapping: mapping.setdefault(query, 2)),
        )
        layout = 'colliding' if collisions else 'distinct'
        for name, prepare, mutate in workloads:
            results[f'ordered.{name}_{layout}'] = measure_ordered_mutation(
                prepare, mutate, number, rounds
            )
    return results


def ordered_merge_workloads(size: int) -> dict[str, Callable[[], object]]:
    pairs = [(i, i) for i in range(size)]
    source = dict(pairs)
    from_pairs = OrderedDict(pairs)
    from_dict = OrderedDict(source)
    return {
        'ordered.construct_pairs': lambda: OrderedDict(pairs),
        'ordered.construct_dict': lambda: OrderedDict(source),
        'ordered.update_pairs': lambda: from_pairs.update(pairs),
        'ordered.update_dict': lambda: from_dict.update(source),
    }


def identity_construct_workloads(size: int) -> dict[str, Callable[[], object]]:
    keys = [object() for _ in range(size)]
    pairs = [(key, 0) for key in keys]
    repeated_keys = [keys[i % max(1, size // 100)] for i in range(size)]
    repeated_pairs = [(key, 0) for key in repeated_keys]
    return {
        'dict.pairs': lambda: dict(pairs),
        'IdentityDict.pairs': lambda: IdentityDict(pairs),
        'dict.repeated_pairs': lambda: dict(repeated_pairs),
        'IdentityDict.repeated_pairs': lambda: IdentityDict(repeated_pairs),
        'dict.pair_iterator': lambda: dict(iter(pairs)),
        'IdentityDict.pair_iterator': lambda: IdentityDict(iter(pairs)),
        'set.list': lambda: set(keys),
        'IdentitySet.list': lambda: IdentitySet(keys),
        'set.repeated_list': lambda: set(repeated_keys),
        'IdentitySet.repeated_list': lambda: IdentitySet(repeated_keys),
        'set.iterator': lambda: set(iter(keys)),
        'IdentitySet.iterator': lambda: IdentitySet(iter(keys)),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--size', action='append', type=int, help='workload size, repeatable')
    parser.add_argument('--number', default=100, type=int)
    parser.add_argument('--rounds', default=5, type=int)
    suites = parser.add_mutually_exclusive_group()
    suites.add_argument(
        '--ordered-mutations', action='store_true', help='run only the OrderedDict mutation suite'
    )
    suites.add_argument(
        '--ordered-merge', action='store_true', help='run only the OrderedDict merge suite'
    )
    suites.add_argument(
        '--identity-construct',
        action='store_true',
        help='compare identity and standard containers when constructing from prebuilt objects',
    )
    args = parser.parse_args()
    sizes = args.size or (
        [100, 1000, 10_000] if args.ordered_merge else [100, 1000, 10_000, 100_000]
    )
    if min(*sizes, args.number, args.rounds) < 1:
        parser.error('size, number, and rounds must be positive')
    results = {}
    for size in sizes:
        if args.ordered_mutations:
            results[size] = {
                'operations': ordered_mutation_workloads(size, args.number, args.rounds)
            }
            continue
        if args.ordered_merge:
            operations, storage = ordered_merge_workloads(size), {}
        elif args.identity_construct:
            operations, storage = identity_construct_workloads(size), {}
        else:
            operations, storage = workloads(size)
        measured = {
            name: measure(operation, args.number, args.rounds)
            for name, operation in operations.items()
        }
        if not (args.ordered_merge or args.identity_construct):
            measured.update(inplace_xor_workloads(size, args.number, args.rounds))
        results[size] = {'storage_bytes': storage, 'operations': measured}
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
