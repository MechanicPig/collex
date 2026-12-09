import os
import subprocess
import sys
import sysconfig
from collections.abc import Iterator
from concurrent import interpreters
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier, Event
from typing import cast

import pytest

from collex import IdentityDict, IdentitySet, OrderedDict, SequenceProxy, SetProxy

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


def test_native_types_are_isolated_between_interpreters() -> None:
    results = interpreters.create_queue()
    script = """
import gc
import sys

gil_enabled = sys._is_gil_enabled()
from collex import IdentityDict, IdentitySet, OrderedDict, SequenceProxy, SetProxy
assert sys._is_gil_enabled() == gil_enabled

class Derived(IdentityDict):
    pass

ordered = OrderedDict(a=1, b=2)
ordered.move_to_end('a')
assert list(ordered.items()) == [('b', 2), ('a', 1)]
identity = Derived([(ordered, 'value')])
assert list(identity.copy().items()) == [(ordered, 'value')]
assert IdentitySet([ordered]) == identity.keys()
assert SequenceProxy(sequence=[1, 2, 2]).count(2) == 2
assert SetProxy(set={1}).isdisjoint(SetProxy({2}))
types = (OrderedDict, IdentityDict, IdentitySet, SequenceProxy, SetProxy,
         type(ordered.keys()), type(iter(ordered)), type(identity.items()),
         type(iter(identity)), type(iter(IdentitySet())))
results.put(tuple(map(id, types)))

# Leave a native cycle behind and run collection before interpreter teardown.
ordered['iterator'] = iter(ordered)
identity[identity] = identity.items()
del identity, ordered
gc.collect()
"""
    ordered = OrderedDict(a=1)
    identity = IdentityDict([(ordered, None)])
    main_types = {
        id(cls)
        for cls in (
            OrderedDict,
            IdentityDict,
            IdentitySet,
            SequenceProxy,
            SetProxy,
            type(ordered.keys()),
            type(iter(ordered)),
            type(identity.items()),
            type(iter(identity)),
            type(iter(IdentitySet())),
        )
    }
    keeper = interpreters.create()
    try:
        keeper.prepare_main(results=results)
        keeper.exec(script)
        keeper_types = set(cast(tuple[int, ...], results.get(timeout=5)))
        assert keeper_types.isdisjoint(main_types)
        with ThreadPoolExecutor(max_workers=2) as pool:
            for _ in range(3):
                visitor = interpreters.create()
                try:
                    visitor.prepare_main(results=results)
                    futures = (pool.submit(keeper.exec, script), pool.submit(visitor.exec, script))
                    for future in futures:
                        future.result(timeout=10)
                    groups = [set(cast(tuple[int, ...], results.get(timeout=5))) for _ in futures]
                    groups.remove(keeper_types)
                    assert groups[0].isdisjoint(main_types | keeper_types)
                finally:
                    visitor.close()
                keeper.exec(script)
                assert set(cast(tuple[int, ...], results.get(timeout=5))) == keeper_types
    finally:
        keeper.close()
    assert identity[ordered] is None
    assert list(ordered.items()) == [('a', 1)]


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
def test_shared_containers_and_iterators() -> None:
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


@pytest.mark.skipif(not IS_FREE_THREADED, reason='requires a free-threaded build')
def test_ordered_mutation_remains_guarded_during_hash_callback() -> None:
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
