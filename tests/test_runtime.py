import os
import subprocess
import sys
import sysconfig
from collections.abc import Iterator
from concurrent import interpreters
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier, Event

import pytest

from collex import CaseFoldDict, CaseFoldSet, IdentityDict, IdentitySet, OrderedDict

IS_FREE_THREADED = bool(sysconfig.get_config_var('Py_GIL_DISABLED'))


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
def test_import_does_not_enable_gil() -> None:
    env = os.environ.copy()
    env.pop('PYTHON_GIL', None)
    subprocess.run(
        [
            sys.executable,
            '-Werror::RuntimeWarning',
            '-c',
            'import sys; assert not sys._is_gil_enabled(); '
            'import collex; assert not sys._is_gil_enabled()',
        ],
        check=True,
        env=env,
        timeout=30,
    )


def test_import_rejects_isolated_subinterpreters() -> None:
    interpreter = interpreters.create()
    try:
        with pytest.raises(interpreters.ExecutionFailed, match=r'ImportError.*collex\._ordered'):
            interpreter.exec('import collex')
    finally:
        interpreter.close()


def test_ordered_views_keep_native_comparisons() -> None:
    ordered = OrderedDict(a=1)
    folded = CaseFoldDict(A=1)
    assert isinstance(ordered.keys(), type({}.keys()))
    assert isinstance(ordered.items(), type({}.items()))
    assert isinstance(ordered.values(), type({}.values()))
    for left, right in (
        (ordered.keys(), folded.keys()),
        (ordered.items(), folded.items()),
        (ordered.keys(), CaseFoldSet(['A'])),
    ):
        assert left == right and right == left
        assert left <= right and right <= left

    unhashable = OrderedDict(a=[1])
    expected = {'a': [1]}
    assert unhashable.items() == expected.items()
    assert expected.items() == unhashable.items()


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
def test_shared_containers_and_iterators() -> None:
    assert not sys._is_gil_enabled()
    workers = 4
    keys = tuple(object() for _ in range(800))
    ordered = OrderedDict[int, int]()
    identity = IdentityDict[object, int]()
    members = IdentitySet[object]()
    start = Barrier(workers, timeout=10)

    def write(worker: int) -> None:
        start.wait()
        for index in range(worker, len(keys), workers):
            key = keys[index]
            ordered[index] = index
            identity[key] = index
            members.add(key)
            if index % 8 >= workers:
                assert ordered.pop(index) == index
                assert identity.pop(key) == index
                members.remove(key)

    def drain(iterator: Iterator[object]) -> list[object]:
        start.wait()
        return list(iterator)

    with ThreadPoolExecutor(max_workers=workers) as pool:
        list(pool.map(write, range(workers)))
        expected = {index for index in range(len(keys)) if index % 8 < workers}
        for container in (ordered.items(), identity.items(), members):
            iterator = iter(container)
            drained = [item for batch in pool.map(drain, [iterator] * workers) for item in batch]
            assert len(drained) == len(expected)
            assert set(drained) == set(container)
    assert set(ordered) == expected
    assert set(identity.values()) == expected
    assert members == identity.keys()


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
def test_native_scans_lock_both_owners() -> None:
    assert not sys._is_gil_enabled()
    keys = tuple(object() for _ in range(128))
    left, right = IdentitySet(keys), IdentitySet(keys)
    mapping = IdentityDict.fromkeys(keys, 1)
    start = Barrier(3, timeout=10)

    def compare(first: IdentitySet[object], second: IdentitySet[object]) -> None:
        start.wait()
        for _ in range(250):
            assert first == second
            assert first & second == first
            selected = first & mapping.keys()
            assert len(selected) in (len(keys), len(keys) - 1)
            assert selected <= first

    def mutate() -> None:
        start.wait()
        for key in keys:
            del mapping[key]
            mapping[key] = 1

    with ThreadPoolExecutor(max_workers=3) as pool:
        futures = (
            pool.submit(compare, left, right),
            pool.submit(compare, right, left),
            pool.submit(mutate),
        )
        for future in futures:
            future.result(timeout=20)


@pytest.mark.parametrize('anchor', ['old', 42])
def test_ordered_lookup_rejects_replaced_nodes_after_equality(anchor: str | int) -> None:
    entered = Event()
    release = Event()

    class Query:
        def __hash__(self) -> int:
            return hash(anchor)

        def __eq__(self, other: object) -> bool:
            if other != anchor:
                return False
            entered.set()
            assert release.wait(10)
            return True

    mapping = OrderedDict[object, int]([(anchor, 1), ('next', 2)])
    with ThreadPoolExecutor(max_workers=1) as pool:
        future = pool.submit(mapping.peek_after, Query())
        try:
            assert entered.wait(10)
            mapping.clear()
            mapping.update((i, i) for i in range(100, 200))
        finally:
            release.set()
        with pytest.raises(RuntimeError, match='mutated during lookup'):
            future.result(timeout=10)
    assert list(mapping.items()) == [(i, i) for i in range(100, 200)]
    assert mapping.peek_after(100) == 101


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
def test_ordered_mutation_remains_guarded_during_hash_callback() -> None:
    assert not sys._is_gil_enabled()
    entered = Event()
    release = Event()

    class Key:
        def __hash__(self) -> int:
            entered.set()
            assert release.wait(10)
            return 42

    mapping = OrderedDict[object, int]([('old', 1)])
    key = Key()
    with ThreadPoolExecutor(max_workers=1) as pool:
        future = pool.submit(mapping.__setitem__, key, 2)
        try:
            assert entered.wait(10)
            assert list(mapping.items()) == [('old', 1)]
            with pytest.raises(RuntimeError, match='reentrant mutation'):
                mapping.clear()
        finally:
            release.set()
        future.result(timeout=10)
    assert list(mapping.items()) == [('old', 1), (key, 2)]


def _exercise_order_updates() -> None:
    assert not sys._is_gil_enabled()
    mapping = OrderedDict.fromkeys(range(8), 0)
    start = Barrier(3, timeout=10)

    def move(key: int) -> None:
        start.wait()
        for _ in range(1_000):
            mapping.move_to_end(key)
            mapping.move_to_end(key, last=False)

    def update() -> None:
        start.wait()
        for _ in range(1_000):
            mapping[8] = 0
            mapping.swap(6, 7)
            mapping.rename_key(8, 9)
            assert mapping.pop(9) == 0

    with ThreadPoolExecutor(max_workers=3) as pool:
        futures = (pool.submit(move, 0), pool.submit(move, 1), pool.submit(update))
        for future in futures:
            future.result()
    assert dict(mapping) == dict.fromkeys(range(8), 0)
    keys = list(mapping)
    assert len(keys) == 8 and set(keys) == set(range(8))
    assert list(reversed(mapping)) == keys[::-1]
    assert list(mapping.items()) == [(key, 0) for key in keys]


def _exercise_native_intersection_update() -> None:
    assert not sys._is_gil_enabled()
    keys = tuple(object() for _ in range(1_000))
    added = object()
    source = (*keys, added)
    for other in (IdentitySet(source), IdentityDict.fromkeys(source, None).keys(), set(source)):
        members = IdentitySet(keys)
        start = Barrier(2, timeout=10)

        def intersect() -> None:
            start.wait()
            for _ in range(350):
                members.__iand__(other)

        def insert() -> None:
            start.wait()
            for _ in range(1_500):
                members.discard(added)
                members.add(added)
                assert added in members

        with ThreadPoolExecutor(max_workers=2) as pool:
            futures = (pool.submit(intersect), pool.submit(insert))
            for future in futures:
                future.result()
        assert members == IdentitySet(source)
        members.intersection_update(other)
        assert members == IdentitySet(source)


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
@pytest.mark.parametrize(
    'worker', ['_exercise_order_updates', '_exercise_native_intersection_update']
)
def test_concurrent_mutations(worker: str) -> None:
    subprocess.run(
        [
            sys.executable,
            '-c',
            'import runpy, sys; runpy.run_path(sys.argv[1])[sys.argv[2]]()',
            __file__,
            worker,
        ],
        check=True,
        timeout=30,
    )
