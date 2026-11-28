"""Measure container timings and peak traced allocations with a fixed workload."""

import argparse
import json
import platform
import tracemalloc
from collections import OrderedDict as NativeOrderedDict
from collections.abc import Callable
from timeit import repeat

from collex import IdentityDict, IdentitySet, OrderedDict, SequenceProxy


def workloads(size: int) -> dict[str, Callable[[], object]]:
    keys = [object() for _ in range(size)]
    entries = dict.fromkeys(keys, 0)
    ordered = OrderedDict(entries)
    native_ordered = NativeOrderedDict(entries)
    large = IdentitySet(keys)
    small = IdentitySet(keys[:8])
    views = IdentityDict(entries.items()).keys()
    proxy = SequenceProxy(keys)
    anchor = keys[size // 2]
    temporary = object()

    def relative_update() -> None:
        ordered.insert_before(anchor, temporary, 0)
        del ordered[temporary]

    return {
        'ordered.construct': lambda: OrderedDict(entries),
        'ordered.keys': lambda: list(ordered),
        'ordered.items': lambda: list(ordered.items()),
        'ordered.insert_delete': relative_update,
        'collections.OrderedDict.keys': lambda: list(native_ordered),
        'identity.intersection_large_left': lambda: large & small,
        'identity.intersection_small_left': lambda: small & large,
        'identity.intersection_keys': lambda: small & views,
        'identity.compare_keys': lambda: small <= views,
        'identity.symmetric_difference': lambda: small ^ views,
        'proxy.iterate': lambda: list(proxy),
    }


def measure(operation: Callable[[], object], number: int, rounds: int) -> dict[str, float | int]:
    duration = min(repeat(operation, number=number, repeat=rounds))
    tracemalloc.start()
    try:
        result = operation()
        _, peak = tracemalloc.get_traced_memory()
    finally:
        tracemalloc.stop()
    del result
    return {'ns_per_call': round(duration * 1e9 / number), 'peak_bytes': peak}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--size', default=10_000, type=int)
    parser.add_argument('--number', default=100, type=int)
    parser.add_argument('--rounds', default=5, type=int)
    args = parser.parse_args()
    if min(args.size, args.number, args.rounds) < 1:
        parser.error('size, number, and rounds must be positive')
    results = {
        name: measure(operation, args.number, args.rounds)
        for name, operation in workloads(args.size).items()
    }
    print(
        json.dumps(
            {'python': platform.python_version(), **vars(args), 'results': results}, indent=2
        )
    )


if __name__ == '__main__':
    main()
