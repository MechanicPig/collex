import gc
import pickle
import subprocess
import sys
import weakref
from collections.abc import (
    Callable,
    ItemsView,
    Iterator,
    KeysView,
    Reversible,
    Sequence,
    Set,
    ValuesView,
)
from copy import copy, deepcopy
from ctypes import c_ssize_t, c_void_p, py_object, pythonapi
from inspect import signature
from operator import iadd, iand, imul, ior, isub, ixor, length_hint
from types import MappingProxyType
from typing import cast

import pytest

from collex import (
    CaseFoldDict,
    FrozenCaseFoldSet,
    IdentityDict,
    IdentitySet,
    KeyedOrderedDict,
    MappingProxy,
    OrderedDict,
    SequenceProxy,
    SetProxy,
)

if sys.version_info >= (3, 15):
    from builtins import frozendict

    from collex import FrozenCaseFoldDict

    type _Frozen = FrozenCaseFoldSet | FrozenCaseFoldDict[int]
    FROZEN_CASES = [(FrozenCaseFoldSet(['a']), ['b']), (FrozenCaseFoldDict(a=1), {'b': 2})]
    NATIVE_DICTS = [{0: 1}, frozendict.fromkeys((0,), 1), type('D', (dict,), {})()]
else:
    type _Frozen = FrozenCaseFoldSet
    FROZEN_CASES = [(FrozenCaseFoldSet(['a']), ['b'])]
    NATIVE_DICTS = [{0: 1}, type('D', (dict,), {})()]


def test_ordered_dict_relative_order() -> None:
    mapping = OrderedDict(a=1, d=4)
    mapping.insert_before('d', 'b', 2)
    mapping.insert_after('b', 'c', 3)
    mapping['b'] = 20
    assert list(mapping.items()) == [('a', 1), ('b', 20), ('c', 3), ('d', 4)]
    mapping.move_before('d', 'a')
    mapping.move_after('a', 'c')
    mapping.move_after('a', 'a')
    assert list(mapping) == ['d', 'b', 'c', 'a']
    mapping.move_to_end('c', last=False)
    assert list(reversed(mapping)) == ['a', 'b', 'd', 'c']
    assert mapping.popitem(last=False) == ('c', 3)
    assert mapping.popitem() == ('a', 1)
    assert list(mapping) == ['d', 'b']


def test_ordered_move_to_end_preserves_argument_and_truth_conversion() -> None:
    mapping = OrderedDict(a=1, b=2, c=3)
    mapping.move_to_end('b', False)
    assert list(mapping) == ['b', 'a', 'c']
    mapping.move_to_end('b')
    assert list(mapping) == ['a', 'c', 'b']
    mapping.move_to_end(key='b', last=False)
    assert list(mapping) == ['b', 'a', 'c']
    mapping.move_to_end(key='b')
    assert list(mapping) == ['a', 'c', 'b']

    class BrokenTruth:
        def __bool__(self) -> bool:
            raise LookupError('invalid last')

    last = cast(bool, BrokenTruth())
    with pytest.raises(LookupError, match='invalid last'):
        mapping.move_to_end('b', last)
    with pytest.raises(LookupError, match='invalid last'):
        mapping.move_to_end('b', last=last)
    with pytest.raises(TypeError):
        mapping.move_to_end('b', **{'last\0': False})
    assert list(mapping) == ['a', 'c', 'b']


def test_ordered_dict_update_applies_positional_items_before_keywords() -> None:
    mapping = OrderedDict(a=1)
    mapping.update([('b', 2), ('c', 3)], **{'b': 4, 'd': 5})
    assert list(mapping.items()) == [('a', 1), ('b', 4), ('c', 3), ('d', 5)]


def test_ordered_merge_distinguishes_exact_tuples_and_tuple_subclasses() -> None:
    calls: list[str] = []

    class Pair(tuple[str, int]):
        def __iter__(self) -> Iterator[str | int]:
            calls.append('iterated pair')
            yield 'from_iter'
            yield 2

    pairs = [('exact', 1), Pair(('stored', 0))]
    mapping = OrderedDict(pairs, keyword=3)
    assert list(mapping.items()) == [('exact', 1), ('from_iter', 2), ('keyword', 3)]
    mapping.update(pairs)
    assert list(mapping.items()) == [('exact', 1), ('from_iter', 2), ('keyword', 3)]
    assert calls == ['iterated pair', 'iterated pair']
    mapping.update(mapping)
    mapping |= [('exact', 4), ('union', 5)]
    assert list(mapping.items()) == [('exact', 4), ('from_iter', 2), ('keyword', 3), ('union', 5)]


@pytest.mark.parametrize(
    ('pair', 'message'),
    [
        ((), 'need more than 0 values'),
        (('short',), 'need more than 1 value'),
        (('long', 2, 3), 'too many values to unpack'),
    ],
)
def test_ordered_merge_invalid_tuple_keeps_partial_update(
    pair: tuple[object, ...], message: str
) -> None:
    mapping = OrderedDict(existing=0)
    with pytest.raises(ValueError, match=message):
        getattr(mapping, 'update')([('applied', 1), pair, ('late', 2)], keyword=3)
    assert list(mapping.items()) == [('existing', 0), ('applied', 1)]


def test_ordered_merge_lazy_pair_consumes_only_three_items() -> None:
    def pair() -> Iterator[object]:
        yield 'first'
        yield 1
        yield 'extra'
        raise AssertionError('read past the third item')

    mapping = OrderedDict(existing=0)
    with pytest.raises(ValueError, match='too many values to unpack'):
        getattr(mapping, 'update')([('applied', 1), pair()])
    assert list(mapping.items()) == [('existing', 0), ('applied', 1)]


@pytest.mark.parametrize('inner', [False, True])
def test_ordered_merge_preserves_iterator_errors(inner: bool) -> None:
    def pairs() -> Iterator[tuple[str, int]]:
        yield 'applied', 1
        raise LookupError('iteration failed')

    def pair() -> Iterator[object]:
        yield 'incomplete'
        yield 2
        raise LookupError('iteration failed')

    mapping = OrderedDict(existing=0)
    with pytest.raises(LookupError, match='iteration failed'):
        getattr(mapping, 'update')([('applied', 1), pair()] if inner else pairs(), keyword=3)
    assert list(mapping.items()) == [('existing', 0), ('applied', 1)]


def test_ordered_merge_snapshots_exact_dict_and_calls_subclass_setter() -> None:
    source = {'first': 1, 'second': 2, 'stop': 3, 'late': 4}
    calls: list[tuple[str, int]] = []

    class Receiver(OrderedDict[str, int]):
        def __setitem__(self, key: str, value: int, /) -> None:
            calls.append((key, value))
            if key == 'first':
                source.clear()
            if key == 'stop':
                raise LookupError('setter failed')
            super().__setitem__(key, value)

    mapping = Receiver()
    with pytest.raises(LookupError, match='setter failed'):
        mapping.update(source, keyword=5)
    assert source == {}
    assert calls == [('first', 1), ('second', 2), ('stop', 3)]
    assert list(mapping.items()) == [('first', 1), ('second', 2)]


@pytest.mark.parametrize('method', ['hash', 'eq'])
def test_ordered_merge_setitem_error_keeps_partial_update(method: str) -> None:
    armed = False

    class Key:
        def __hash__(self) -> int:
            if armed and method == 'hash':
                raise ValueError('key callback failed')
            return 42

        def __eq__(self, other: object) -> bool:
            if armed and method == 'eq':
                raise ValueError('key callback failed')
            return self is other

    stored, failing = Key(), Key()
    mapping: OrderedDict[object, int] = OrderedDict([(stored, 0)])
    armed = True
    with pytest.raises(ValueError, match='key callback failed'):
        mapping.update([('applied', 1), (failing, 2), ('late', 3)])
    armed = False
    assert list(mapping.items()) == [(stored, 0), ('applied', 1)]
    assert dict(dict.items(mapping)) == {stored: 0, 'applied': 1}
    mapping.update([(failing, 2)])
    assert list(mapping) == [stored, 'applied', failing]


def test_ordered_dict_checks_anchors_and_duplicate_keys() -> None:
    key = (1, 2)
    missing = (3, 4)
    mapping: OrderedDict[tuple[int, int], int] = OrderedDict({key: 3})
    with pytest.raises(KeyError) as error:
        mapping.insert_after(missing, key, 4)
    assert error.value.args == (missing,)
    with pytest.raises(KeyError) as error:
        mapping.insert_before(key, key, 4)
    assert error.value.args == (key,)
    assert list(mapping.items()) == [(key, 3)]


def test_ordered_relative_operations_check_the_anchor_first() -> None:
    class UnhashableKey:
        def __hash__(self) -> int:
            raise AssertionError('looked up the key before the anchor')

    mapping: OrderedDict[object, object] = OrderedDict(a=1, b=2)
    key = UnhashableKey()
    for insert in (mapping.insert_before, mapping.insert_after):
        with pytest.raises(KeyError) as error:
            insert('missing anchor', key, None)
        assert error.value.args == ('missing anchor',)
        with pytest.raises(KeyError) as error:
            insert('a', 'b', None)
        assert error.value.args == ('b',)
    for move in (mapping.move_before, mapping.move_after):
        with pytest.raises(KeyError) as error:
            move(key, 'missing anchor')
        assert error.value.args == ('missing anchor',)
        with pytest.raises(KeyError) as error:
            move('missing key', 'a')
        assert error.value.args == ('missing key',)
    assert list(mapping.items()) == [('a', 1), ('b', 2)]


def test_ordered_relative_operations_handle_head_and_tail() -> None:
    mapping: OrderedDict[str, object] = OrderedDict(head=1, tail=2)
    mapping.insert_before('head', 'first', None)
    mapping.insert_after('tail', 'last', None)
    assert list(mapping.items()) == [('first', None), ('head', 1), ('tail', 2), ('last', None)]
    mapping.move_after('first', 'last')
    mapping.move_before('last', 'head')
    assert list(mapping) == ['last', 'head', 'tail', 'first']

    iterator = iter(mapping)
    mapping.move_after('last', 'last')
    mapping.move_before('first', 'first')
    assert list(iterator) == ['last', 'head', 'tail', 'first']


@pytest.mark.parametrize('callback', ['hash', 'eq'])
def test_ordered_relative_operations_guard_callbacks(callback: str) -> None:
    mapping: OrderedDict[object, object] = OrderedDict()

    class Key:
        def __hash__(self) -> int:
            return 42

        def __eq__(self, other: object) -> bool:
            if callback == 'eq':
                mapping.clear()
            return self is other

    class Query:
        def __hash__(self) -> int:
            if callback == 'hash':
                mapping.clear()
            return 42

    anchor = Key()
    mapping[anchor] = 1
    query = Query()
    for insert in (mapping.insert_before, mapping.insert_after):
        with pytest.raises(RuntimeError, match='reentrant mutation'):
            insert(anchor, query, None)
    for move in (mapping.move_before, mapping.move_after):
        with pytest.raises(RuntimeError, match='reentrant mutation'):
            move(query, anchor)
    assert list(mapping.items()) == [(anchor, 1)]
    mapping.insert_after(anchor, 'tail', None)
    assert list(mapping) == [anchor, 'tail']


def test_ordered_iterators_ignore_mutation_guard_without_order_change() -> None:
    mapping: OrderedDict[object, int] = OrderedDict([('a', 1), ('b', 2)])
    iterators = [iter(mapping)]

    class MissingKey:
        def __hash__(self) -> int:
            assert next(iterators[0]) == 'a'
            iterators.append(iter(mapping))
            return hash('missing')

    assert mapping.pop(MissingKey(), None) is None
    assert list(iterators[0]) == ['b']
    assert list(iterators[1]) == ['a', 'b']


def test_ordered_rename_key_preserves_value_and_position() -> None:
    value = object()
    mapping: OrderedDict[str | int, object] = OrderedDict([('a', 1), ('b', value), ('c', 3)])
    it = iter(mapping)
    mapping.rename_key('b', 0)
    with pytest.raises(RuntimeError, match='mutated during iteration'):
        next(it)
    assert list(mapping) == ['a', 0, 'c']
    assert mapping[0] is value
    assert mapping.peek_after('a') == 0
    assert list(reversed(mapping)) == ['c', 0, 'a']
    assert 'b' not in mapping

    it = iter(mapping)
    mapping.rename_key(0, 0)
    for old, new, missing in [('missing', 0, 'missing'), ('a', 0, 0)]:
        with pytest.raises(KeyError) as error:
            mapping.rename_key(old, new)
        assert error.value.args == (missing,)
    assert list(it) == ['a', 0, 'c']
    assert mapping.pop(0) is value


def test_ordered_rename_key_across_backing_table_rebuilds() -> None:
    mapping = OrderedDict(a=1, b=2, c=3)
    old = 'b'
    for i in range(100):
        new = f'key{i}'
        mapping.rename_key(old, new)
        assert list(mapping.items()) == [('a', 1), (new, 2), ('c', 3)]
        assert mapping.peek_before(new) == 'a'
        assert mapping.peek_after(new) == 'c'
        old = new


@pytest.mark.parametrize('callback', ['hash', 'eq'])
def test_ordered_rename_key_rejects_reentrant_mutation(callback: str) -> None:
    mapping: OrderedDict[object, int] = OrderedDict()

    class ExistingKey:
        def __hash__(self) -> int:
            return 42

        def __eq__(self, other: object) -> bool:
            if callback == 'eq':
                mapping.clear()
            return self is other

    class NewKey:
        def __hash__(self) -> int:
            if callback == 'hash':
                mapping.clear()
            return 42

    existing = ExistingKey()
    mapping[existing] = 1
    mapping['old'] = 2
    with pytest.raises(RuntimeError, match='reentrant mutation'):
        mapping.rename_key('old', NewKey())
    assert list(mapping.items()) == [(existing, 1), ('old', 2)]
    mapping.rename_key('old', 'new')
    assert list(mapping.items()) == [(existing, 1), ('new', 2)]


@pytest.mark.implementation
def test_ordered_rename_key_does_not_overwrite_on_changing_equality() -> None:
    # Make the new key collide with an existing one only at the second lookup.
    class NewKey:
        calls = 0

        def __hash__(self) -> int:
            self.calls += 1
            return 42

    class ExistingKey:
        def __hash__(self) -> int:
            return 42

        def __eq__(self, other: object) -> bool:
            return isinstance(other, NewKey) and other.calls > 1

    existing, new = ExistingKey(), NewKey()
    mapping: OrderedDict[object, int] = OrderedDict([(existing, 1), ('old', 2)])
    with pytest.raises(KeyError) as error:
        mapping.rename_key('old', new)
    assert error.value.args[0] is new
    assert list(mapping.items()) == [(existing, 1), ('old', 2)]


def test_ordered_relative_insertion_keeps_position_across_index_growth() -> None:
    mapping: OrderedDict[int, int] = OrderedDict()
    with pytest.raises(KeyError) as error:
        mapping.insert_after(0, 1, 1)
    assert error.value.args == (0,)

    mapping[0] = 0
    iterator = iter(mapping)
    mapping.insert_before(0, -1, -1)
    with pytest.raises(RuntimeError, match='mutated during iteration'):
        next(iterator)
    mapping.insert_after(0, 1, 1)
    for key in range(2, 100):
        mapping.insert_before(0, -key, -key)
        mapping.insert_after(0, key, key)
    mapping[100] = 100

    expected = [*range(-1, -100, -1), 0, *range(99, 0, -1), 100]
    assert list(mapping) == expected
    assert list(reversed(mapping)) == expected[::-1]
    assert dict(dict.items(mapping)) == {key: key for key in expected}


def test_ordered_relative_insertion_propagates_backing_lookup_error() -> None:
    remaining = 0

    class Key:
        def __hash__(self) -> int:
            return 42

        def __eq__(self, other: object) -> bool:
            nonlocal remaining
            if remaining:
                remaining -= 1
                if remaining == 0:
                    raise ValueError('backing lookup failed')
            return self is other

    first, second = Key(), Key()
    mapping: OrderedDict[object, int] = OrderedDict([(first, 1), ('anchor', 2)])
    iterator = iter(mapping)
    remaining = 2
    with pytest.raises(ValueError, match='backing lookup failed'):
        mapping.insert_before('anchor', second, 3)
    assert list(iterator) == [first, 'anchor']
    assert list(dict.items(mapping)) == [(first, 1), ('anchor', 2)]
    mapping.insert_before('anchor', second, 3)
    assert list(mapping) == [first, second, 'anchor']


def test_ordered_index_tracks_unicode_conversion_and_compaction() -> None:
    mapping: OrderedDict[str | int, int] = OrderedDict((str(i), i) for i in range(5))
    mapping.move_before('4', '0')
    del mapping['1']
    mapping.insert_after('4', 10, 10)
    assert mapping.popitem(last=False) == ('4', 4)
    assert mapping.pop(10) == 10
    assert list(mapping) == ['0', '2', '3']

    for i in range(11, 100):
        mapping.insert_after('0', i, i)
    assert mapping.peek_after('0') == 99
    assert mapping.peek_before('2') == 11
    assert list(mapping) == ['0', *range(99, 10, -1), '2', '3']
    assert dict(dict.items(mapping)) == {'0': 0, '2': 2, '3': 3, **{i: i for i in range(11, 100)}}


def test_ordered_lookup_allows_value_update_during_equality() -> None:
    class Query:
        def __hash__(self) -> int:
            return hash('anchor')

        def __eq__(self, other: object) -> bool:
            mapping['anchor'] = 3
            return other == 'anchor'

    mapping: OrderedDict[object, int] = OrderedDict(anchor=1, next=2)
    assert mapping.peek_after(Query()) == 'next'
    assert list(mapping.items()) == [('anchor', 3), ('next', 2)]


@pytest.mark.implementation
def test_ordered_deletions_notify_dict_watchers() -> None:
    testcapi = pytest.importorskip('_testcapi')
    mapping = OrderedDict(a=1, b=2, c=3, d=4)
    watcher = testcapi.add_dict_watcher(0)  # Record events in order.
    try:
        testcapi.watch_dict(watcher, mapping)
        try:
            mapping.rename_key('a', 'alpha')
            del mapping['b']
            assert mapping.pop('c') == 3
            assert mapping.popitem(last=False) == ('alpha', 1)
            assert testcapi.get_dict_watcher_events() == [
                'new:alpha:1',
                'del:a',
                'del:b',
                'del:c',
                'del:alpha',
            ]
        finally:
            testcapi.unwatch_dict(watcher, mapping)
    finally:
        testcapi.clear_dict_watcher(watcher)


@pytest.mark.parametrize('populated', [False, True])
@pytest.mark.parametrize('collision', [False, True])
@pytest.mark.parametrize(
    'check_hash_calls', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_ordered_delete_missing_key(
    populated: bool, collision: bool, check_hash_calls: bool
) -> None:
    class Key:
        def __init__(self, hash_value: int) -> None:
            self.hash_value = hash_value
            self.calls = 0

        def __hash__(self) -> int:
            self.calls += 1
            return self.hash_value

    stored = Key(42)
    query = Key(42 if collision else 43)
    mapping: OrderedDict[Key, int] = OrderedDict([(stored, 1)] if populated else [])
    iterator = iter(mapping)
    with pytest.raises(KeyError) as error:
        del mapping[query]
    assert error.value.args[0] is query
    if check_hash_calls:
        assert query.calls <= 1
    assert list(iterator) == ([stored] if populated else [])
    assert list(dict.items(mapping)) == ([(stored, 1)] if populated else [])
    mapping[query] = 2
    del mapping[query]


@pytest.mark.parametrize('failure', ['hash', 'eq'])
def test_ordered_delete_propagates_lookup_error(failure: str) -> None:
    armed = False

    class Key:
        def __hash__(self) -> int:
            if armed and failure == 'hash':
                raise ValueError('hash failed')
            return 42

        def __eq__(self, other: object) -> bool:
            if armed and failure == 'eq':
                raise ValueError('eq failed')
            return self is other

    stored, query = Key(), Key()
    mapping: OrderedDict[Key, int] = OrderedDict([(stored, 1)])
    iterator = iter(mapping)
    armed = True
    with pytest.raises(ValueError, match=f'{failure} failed'):
        del mapping[query]
    armed = False
    assert list(iterator) == [stored]
    assert list(dict.items(mapping)) == [(stored, 1)]
    mapping[query] = 2
    del mapping[query]


@pytest.mark.parametrize('operation', ['pop', 'setdefault'])
@pytest.mark.parametrize('lookup', ['hash', 'eq'])
@pytest.mark.parametrize('failure', ['clear', 'insert', 'move', 'popitem', 'exception'])
def test_ordered_key_mutation_guards_first_lookup(
    operation: str, lookup: str, failure: str
) -> None:
    mapping: OrderedDict[object, object] = OrderedDict(a=1, b=2)
    armed = False

    def callback() -> None:
        if failure == 'clear':
            mapping.clear()
        elif failure == 'insert':
            mapping.insert_after('a', 'c', 3)
        elif failure == 'move':
            mapping.move_before('b', 'a')
        elif failure == 'popitem':
            mapping.popitem()
        else:
            raise ValueError('lookup callback failed')

    class Key:
        def __hash__(self) -> int:
            if armed and lookup == 'hash':
                callback()
            return 42

        def __eq__(self, other: object) -> bool:
            if armed and lookup == 'eq':
                callback()
            return isinstance(other, Key)

    stored = Key()
    mapping[stored] = None
    query = Key()
    call = mapping.pop if operation == 'pop' else mapping.setdefault
    before = list(mapping.items())
    armed = True
    if failure == 'exception':
        with pytest.raises(ValueError, match='lookup callback failed'):
            call(query, 5)
    else:
        with pytest.raises(RuntimeError, match='reentrant mutation'):
            call(query, 5)
    armed = False
    assert list(mapping.items()) == before
    mapping['after'] = True
    del mapping['after']
    assert list(mapping.items()) == before


def test_ordered_pop_and_setdefault_keep_query_and_default_semantics() -> None:
    class Key:
        def __init__(self, value: int) -> None:
            self.value = value

        def __hash__(self) -> int:
            return 42

        def __eq__(self, other: object) -> bool:
            return isinstance(other, Key) and self.value == other.value

    first, equal, missing = Key(1), Key(1), Key(2)
    mapping: OrderedDict[Key, int | None] = OrderedDict([(first, None)])
    before = iter(mapping)
    assert mapping.setdefault(equal, 1) is None
    assert next(before) is first
    assert mapping.pop(missing, None) is None
    with pytest.raises(KeyError) as error:
        mapping.pop(missing)
    assert error.value.args[0] is missing
    assert mapping.setdefault(missing, 2) == 2
    assert list(mapping) == [first, missing]
    assert mapping.pop(equal) is None
    assert list(mapping.items()) == [(missing, 2)]
    mapping[first] = None
    del mapping[equal]
    assert list(mapping.items()) == [(missing, 2)]


def test_ordered_setdefault_dispatches_to_subclass_overrides() -> None:
    calls: list[str] = []

    class Custom(OrderedDict[str, int]):
        def __contains__(self, key: object, /) -> bool:
            calls.append('contains')
            return super().__contains__(key)

        def __getitem__(self, key: str, /) -> int:
            calls.append('get')
            return super().__getitem__(key) + 1

        def __setitem__(self, key: str, value: int, /) -> None:
            calls.append('set')
            super().__setitem__(key, value * 2)

    mapping = Custom(a=3)
    calls.clear()
    original = dict.__getitem__(mapping, 'a')
    assert mapping.setdefault('a', 10) == original + 1
    assert mapping.setdefault('b', 10) == 10
    assert dict.__getitem__(mapping, 'b') == 20
    # Check the current dispatch path as well as the effects of the overrides.
    assert calls == ['contains', 'get', 'contains', 'set']


@pytest.mark.parametrize('last', [False, True])
def test_ordered_popitem_invalidates_iterator(last: bool) -> None:
    mapping = OrderedDict(a=0, b=None)
    iterator = iter(mapping)
    expected = [('b', None), ('a', 0)] if last else [('a', 0), ('b', None)]
    assert mapping.popitem(last=last) == expected[0]
    with pytest.raises(RuntimeError, match='mutated during iteration'):
        next(iterator)
    assert mapping.popitem(last=last) == expected[1]
    with pytest.raises(KeyError, match='dictionary is empty'):
        mapping.popitem(last=last)


@pytest.mark.implementation
@pytest.mark.parametrize('last', [False, True])
def test_ordered_popitem_uses_stored_hash(last: bool) -> None:
    can_hash = True

    class Key:
        def __hash__(self) -> int:
            if not can_hash:
                raise AssertionError('popitem recomputed a stored hash')
            return 42

    a, b = Key(), Key()
    mapping: OrderedDict[Key, int | None] = OrderedDict([(a, 0), (b, None)])
    can_hash = False
    expected = [(b, None), (a, 0)] if last else [(a, 0), (b, None)]
    assert mapping.popitem(last=last) == expected[0]
    assert mapping.popitem(last=last) == expected[1]


@pytest.mark.implementation
@pytest.mark.parametrize('last', [False, True])
def test_ordered_popitem_preserves_mapping_when_tuple_allocation_fails(last: bool) -> None:
    testcapi = pytest.importorskip('_testcapi')
    if hasattr(testcapi, 'call_with_nomemory'):
        _check_popitem_allocation_failure(last)
    else:
        # 3.14's allocation hook affects the entire process, including other threads.
        subprocess.run(
            [
                sys.executable,
                '-c',
                'import runpy, sys; runpy.run_path(sys.argv[1])'
                '["_check_popitem_allocation_failure"](sys.argv[2] == "True")',
                __file__,
                str(last),
            ],
            check=True,
            timeout=30,
        )


def _check_popitem_allocation_failure(last: bool) -> None:
    testcapi = pytest.importorskip('_testcapi')
    call_with_nomemory = getattr(testcapi, 'call_with_nomemory', None)
    OrderedDict(a=1).popitem(last)  # Initialize the keyword parser before fault injection.
    mapping = OrderedDict(a=1, b=2)
    popitem = mapping.popitem
    iterator = iter(mapping)
    with pytest.raises(MemoryError):
        gc.collect()  # Clear the tuple freelist before enabling the allocation hook.
        if call_with_nomemory is not None:
            call_with_nomemory(0, 0, popitem, last)
        else:
            # Reuse a constant argument tuple so the call doesn't replenish
            # the two-element tuple freelist. Fail just the next allocation.
            testcapi.set_nomemory(*(0, 1))
            try:
                popitem(last)
            finally:
                testcapi.remove_mem_hooks()

    assert list(iterator) == ['a', 'b']
    assert list(mapping.items()) == list(dict.items(mapping)) == [('a', 1), ('b', 2)]
    assert popitem(last=last) == (('b', 2) if last else ('a', 1))


@pytest.mark.implementation
@pytest.mark.parametrize('fail_at', [1, 2])
def test_ordered_popitem_propagates_collision_error_and_releases_guard(fail_at: int) -> None:
    # The current path can compare a colliding key during both lookup and deletion.
    mapping: OrderedDict[object, object] = OrderedDict()
    remaining = 0

    class Key:
        def __hash__(self) -> int:
            return 42

        def __eq__(self, other: object) -> bool:
            nonlocal remaining
            if remaining:
                remaining -= 1
                if remaining == 0:
                    mapping.clear()
            return self is other

    first, second = Key(), Key()
    mapping[first] = 1
    mapping[second] = 2
    remaining = fail_at
    with pytest.raises(RuntimeError, match='reentrant mutation'):
        mapping.popitem()
    remaining = 0
    assert list(mapping.items()) == [(first, 1), (second, 2)]
    assert mapping.popitem() == (second, 2)


@pytest.mark.implementation
@pytest.mark.parametrize(
    'operation', ['del', 'pop', 'popitem', 'setdefault hit', 'setdefault miss']
)
def test_ordered_key_mutation_hash_calls(operation: str) -> None:
    calls = 0

    class Key:
        def __hash__(self) -> int:
            nonlocal calls
            calls += 1
            return 42

    key = Key()
    mapping: OrderedDict[Key, int] = OrderedDict()
    if operation != 'setdefault miss':
        mapping[key] = 1
    calls = 0
    if operation == 'del':
        del mapping[key]
    elif operation == 'pop':
        assert mapping.pop(key) == 1
    elif operation == 'popitem':
        assert mapping.popitem() == (key, 1)
    else:
        assert mapping.setdefault(key, 1) == 1
    limit = {
        'del': 2,
        'pop': 2,
        'popitem': 0,
        'setdefault hit': 1,
        'setdefault miss': 1,
    }
    assert calls <= limit[operation]


@pytest.mark.parametrize('operation', ['del', 'pop', 'popitem'])
def test_ordered_removal_publishes_order_before_value_finalizer(operation: str) -> None:
    mapping: OrderedDict[str, object] = OrderedDict()
    observed: list[tuple[list[str], list[str]]] = []

    class Value:
        def __del__(self) -> None:
            observed.append((list(mapping), list(dict.keys(mapping))))
            mapping['from finalizer'] = None

    mapping['keep'] = 1
    mapping['remove'] = Value()
    if operation == 'del':
        del mapping['remove']
    elif operation == 'pop':
        value = mapping.pop('remove')
        assert not observed
        del value
    else:
        item = mapping.popitem()
        assert item[0] == 'remove'
        assert not observed
        del item
    assert observed == [(['keep'], ['keep'])]
    assert list(mapping.items()) == [('keep', 1), ('from finalizer', None)]


def test_ordered_dict_repr_follows_linked_order() -> None:
    mapping: OrderedDict[str, object] = OrderedDict(a=1, b=2, c=3)
    mapping.move_before('c', 'a')
    assert repr(mapping) == "OrderedDict({'c': 3, 'a': 1, 'b': 2})"
    mapping['a'] = mapping
    assert repr(mapping) == "OrderedDict({'c': 3, 'a': ..., 'b': 2})"


def test_ordered_keys_neighbors_and_swap() -> None:
    mapping = OrderedDict(a=1, b=2, c=3, d=4)
    assert mapping.peek_before('b') == 'a' and mapping.peek_after('b') == 'c'
    with pytest.raises(KeyError):
        mapping.peek_before('a')
    with pytest.raises(KeyError):
        mapping.peek_after('d')
    with pytest.raises(KeyError):
        mapping.peek_after('missing')

    iterator = iter(mapping)
    mapping.swap('a', 'd')
    with pytest.raises(RuntimeError, match='mutated during iteration'):
        next(iterator)
    assert list(mapping.items()) == [('d', 4), ('b', 2), ('c', 3), ('a', 1)]
    mapping.swap('c', 'b')
    assert list(mapping) == ['d', 'c', 'b', 'a']
    mapping.swap('c', 'c')
    with pytest.raises(KeyError):
        mapping.swap('missing', 'd')
    assert list(mapping) == ['d', 'c', 'b', 'a']

    keyed = KeyedOrderedDict([1, 2, 3], key=str)
    keyed.swap('1', '3')
    assert keyed.peek_before('2') == '3' and keyed.peek_after('2') == '1'


@pytest.mark.parametrize('direction', ('before', 'after'))
def test_ordered_neighbor_defaults(direction: str) -> None:
    mapping: OrderedDict[object, int] = OrderedDict(a=1, b=2)
    peek = mapping.peek_before if direction == 'before' else mapping.peek_after
    endpoint, anchor, neighbor = ('a', 'b', 'a') if direction == 'before' else ('b', 'a', 'b')
    fallback = object()
    assert peek(anchor, fallback) == neighbor
    assert peek(endpoint, fallback) is fallback
    assert peek('missing', None) is None
    with pytest.raises(KeyError) as error:
        peek(endpoint)
    assert error.value.args == (endpoint,)

    class BrokenKey:
        def __hash__(self) -> int:
            raise KeyError('from hash')

    with pytest.raises(KeyError, match='from hash'):
        peek(BrokenKey(), fallback)

    keyed = KeyedOrderedDict([1, 2], key=str)
    keyed_peek = keyed.peek_before if direction == 'before' else keyed.peek_after
    assert keyed_peek('missing', fallback) is fallback
    with pytest.raises(KeyError):
        keyed_peek('missing')


@pytest.mark.implementation
def test_ordered_iteration_reuses_stored_hashes() -> None:
    calls = 0

    class Key:
        def __hash__(self) -> int:
            nonlocal calls
            calls += 1
            return 42

    key = Key()
    mapping: OrderedDict[Key, int] = OrderedDict()
    mapping[key] = 1
    calls = 0
    assert list(mapping) == list(reversed(mapping)) == [key]
    assert list(mapping.items()) == [(key, 1)]
    assert list(mapping.values()) == [1]
    assert calls == 0


def test_ordered_items_iterator_pickle_preserves_remaining_order() -> None:
    mapping = OrderedDict(a=1, b=2)
    assert list(mapping) == ['a', 'b']
    assert list(reversed(mapping)) == ['b', 'a']
    assert list(mapping.items()) == [('a', 1), ('b', 2)]
    assert list(mapping.values()) == [1, 2]
    items = iter(mapping.items())
    assert next(items) == ('a', 1)
    assert list(pickle.loads(pickle.dumps(items))) == list(items) == [('b', 2)]


@pytest.mark.parametrize('mapping_type', [OrderedDict, IdentityDict])
@pytest.mark.parametrize('reverse', [False, True])
def test_items_iterator_does_not_change_held_tuples(
    mapping_type: type[OrderedDict[int, int] | IdentityDict[int, int]], reverse: bool
) -> None:
    pairs = [(1, 11), (2, 22), (3, 33)]
    mapping = mapping_type(pairs)
    items = reversed(mapping.items()) if reverse else iter(mapping.items())
    if reverse:
        pairs.reverse()

    first = next(items)
    assert first == pairs[0]
    first_hash = hash(first)
    second = next(items)
    third = next(items)
    assert third == pairs[2]
    assert second == pairs[1]
    assert first == pairs[0]
    assert hash(first) == first_hash


@pytest.mark.implementation
@pytest.mark.parametrize('mapping_type', [OrderedDict, IdentityDict])
@pytest.mark.parametrize('reverse', [False, True])
def test_items_iterator_reuses_unshared_tuple_and_clears_its_hash(
    mapping_type: type[OrderedDict[int, int] | IdentityDict[int, int]], reverse: bool
) -> None:
    pairs = [(1, 11), (2, 22)]
    mapping = mapping_type(pairs)
    items = reversed(mapping.items()) if reverse else iter(mapping.items())
    first = next(items)
    first_id = id(first)
    first_hash = hash(first)
    del first

    second = next(items)
    assert id(second) == first_id
    assert hash(second) == hash(pairs[0 if reverse else 1]) != first_hash


@pytest.mark.parametrize('mapping_type', [OrderedDict, IdentityDict])
@pytest.mark.parametrize(
    'reuse_tuple', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_items_iterator_cycle_can_be_collected(
    mapping_type: type[OrderedDict[int, object] | IdentityDict[int, object]],
    reuse_tuple: bool,
) -> None:
    class Value(list[object]):
        pass

    value = Value()
    ref = weakref.ref(value)
    mapping = mapping_type([(1, 10), (2, value)])
    items = iter(mapping.items())
    first = next(items)
    first_id = None
    if reuse_tuple:
        gc.collect()
        assert not gc.is_tracked(first)
        first_id = id(first)
        del first

    second = next(items)
    if first_id is not None:
        assert id(second) == first_id
        assert gc.is_tracked(second)
    assert second[1] is value
    value.append(items)
    value.append(second)
    del value, second, items, mapping
    gc.collect()
    assert ref() is None


@pytest.mark.implementation
@pytest.mark.parametrize('mapping_type', [OrderedDict, IdentityDict])
def test_items_iterator_can_be_reentered_by_previous_value_finalizer(
    mapping_type: type[OrderedDict[int, object] | IdentityDict[int, object]],
) -> None:
    seen: list[tuple[int, object]] = []
    published: list[tuple[int, object]] = []

    class Value:
        def __del__(self) -> None:
            # Tuple recycling must publish both fields before dropping the old value.
            published.extend(ref for ref in gc.get_referents(items) if isinstance(ref, tuple))
            seen.append(next(items))

    mapping = mapping_type([(1, Value()), (2, 'outer'), (3, 'inner')])
    items = iter(mapping.items())
    next(items)
    mapping[1] = None  # The cached tuple now owns the only reference to Value.
    assert next(items) == (2, 'outer')
    assert published == [(2, 'outer')]
    assert seen == [(3, 'inner')]
    assert list(items) == []


def test_ordered_swap_rejects_reentrant_mutation_from_hash() -> None:
    mapping: OrderedDict[object, int] = OrderedDict(a=1, b=2)

    class ReentrantKey:
        def __hash__(self) -> int:
            mapping.clear()
            return 0

    with pytest.raises(RuntimeError, match='reentrant mutation'):
        mapping.swap('a', ReentrantKey())
    assert list(mapping.items()) == [('a', 1), ('b', 2)]


def test_ordered_iterator_cycle_is_collectible() -> None:
    mapping: OrderedDict[str, object] = OrderedDict(a=1)
    mapping['iterator'] = iter(mapping)
    reference = weakref.ref(mapping)
    del mapping
    gc.collect()
    assert reference() is None


def test_ordered_iterator_checks_structural_mutations() -> None:
    mapping = OrderedDict(a=1, b=2)
    iterator = iter(mapping)
    mapping['b'] = 4
    assert next(iterator) == 'a'
    mapping.move_before('b', 'a')
    with pytest.raises(RuntimeError, match='mutated during iteration'):
        next(iterator)


def test_ordered_dictionary_views() -> None:
    mapping = OrderedDict(a=1, b=2)
    keys, items, values = mapping.keys(), mapping.items(), mapping.values()
    assert isinstance(mapping, dict)
    assert isinstance(keys, KeysView)
    assert isinstance(items, ItemsView)
    assert isinstance(values, ValuesView)
    mapping['c'] = 3
    assert list(reversed(keys)) == ['c', 'b', 'a']
    assert list(reversed(items)) == [('c', 3), ('b', 2), ('a', 1)]
    assert list(reversed(values)) == [3, 2, 1]
    assert keys.mapping['c'] == items.mapping['c'] == values.mapping['c'] == 3
    assert keys == {'a', 'b', 'c'}
    assert keys | {'d'} == {'a', 'b', 'c', 'd'}
    assert keys & {'b', 'd'} == {'b'}
    assert keys - {'a', 'b'} == {'c'}
    assert keys ^ {'a', 'd'} == {'b', 'c', 'd'}
    assert keys.isdisjoint({'d'})
    assert {'a'} < keys <= {'a', 'b', 'c'}
    assert items & {('c', 3), ('d', 4)} == {('c', 3)}
    assert isinstance(items.mapping, MappingProxyType)


def test_ordered_mapping_construction_and_pickle() -> None:
    mapping = OrderedDict({'a': 1}) | {'b': 2}
    assert list(({'b': 3} | mapping).items()) == [('b', 2), ('a', 1)]
    mapping |= [('a', 5), ('c', 3)]
    restored = pickle.loads(pickle.dumps(mapping))
    assert isinstance(restored, OrderedDict)
    assert restored == mapping
    assert OrderedDict.fromkeys('ab', 1) == {'a': 1, 'b': 1}
    assert OrderedDict.fromkeys(iterable='ab', value=1) == {'a': 1, 'b': 1}


def test_casefold_dictionary_views_are_live() -> None:
    mapping = CaseFoldDict({'Straße': 4})
    keys, items, values = mapping.keys(), mapping.items(), mapping.values()
    assert 'STRASSE' in keys
    assert ('Straße', 4) in items
    assert ('Straße', 5) not in items
    assert (keys & {'strasse'}).casefolded == {'strasse'}
    mapping |= {'SECOND': 5}
    assert list(reversed(keys)) == ['second', 'strasse']
    assert list(reversed(items)) == [('second', 5), ('strasse', 4)]
    assert getattr(items, 'mapping')['Second'] == 5
    assert values.mapping['SECOND'] == 5
    assert list(reversed(values)) == [5, 4]
    assert 5 in values
    assert 'SECOND' not in getattr(mapping.casefolded.values(), 'mapping')
    assert mapping.popitem() == ('second', 5)

    if sys.version_info >= (3, 15):
        snapshot = FrozenCaseFoldDict(mapping)
        mapping['strasse'] = 6
        assert ('STRASSE', 4) in snapshot.items()
        assert getattr(snapshot.keys(), 'mapping')['STRASSE'] == 4
        assert snapshot.values().mapping['STRASSE'] == 4


if sys.version_info >= (3, 15):

    def test_frozen_casefold_dictionary_stays_read_only_and_supports_copy_and_pickle() -> None:
        value = [1]
        snapshot = FrozenCaseFoldDict({'Straße': value})
        assert not hasattr(snapshot, '__setitem__')
        assert repr(FrozenCaseFoldDict()) == 'FrozenCaseFoldDict()'
        assert repr(snapshot) == "FrozenCaseFoldDict({'strasse': [1]})"

        setattr(snapshot, 'label', 'example')
        copied = copy(snapshot)
        assert copied is not snapshot
        assert copied['STRASSE'] is value
        assert getattr(copied, 'label') == 'example'
        restored = pickle.loads(pickle.dumps(snapshot))
        assert isinstance(restored, FrozenCaseFoldDict)
        assert restored['STRASSE'] == value
        assert getattr(restored, 'label') == 'example'


@pytest.mark.parametrize(('container', 'source'), FROZEN_CASES)
def test_frozen_casefold_storage_cannot_be_reinitialized(
    container: _Frozen, source: object
) -> None:
    backing = container.casefolded
    original_hash = hash(container)
    lookup = {container: 'original'}
    getattr(container, '__init__')(source)
    assert container.casefolded == backing
    assert hash(container) == original_hash
    assert lookup[container] == 'original'
    assert copy(container) == pickle.loads(pickle.dumps(container)) == container


def test_sequence_proxy_keeps_live_read_only_sequence() -> None:
    source = [1, 2]
    proxy = SequenceProxy(source)
    source.extend([2, 3])
    assert isinstance(proxy, Sequence)
    assert list(proxy) == [1, 2, 2, 3]
    assert proxy[-1] == 3
    assert proxy[1:3] == [2, 2]
    assert list(reversed(proxy)) == [3, 2, 2, 1]
    assert proxy.count(2) == 2
    assert proxy.index(2, 2) == 2
    assert 3 in proxy
    assert not hasattr(proxy, 'append')


def test_sequence_proxy_forwards_concatenation_and_repetition() -> None:
    class Count:
        def __index__(self) -> int:
            return 2

    source = [1]
    proxy = SequenceProxy(source)
    assert proxy + [] == [1]
    assert [0] + proxy == [0, 1]
    assert proxy + SequenceProxy(SequenceProxy([2])) == [1, 2]
    assert proxy * 1 == [1]
    assert proxy * Count() == Count() * proxy == [1, 1]
    with pytest.raises(
        TypeError, match=r"^'\+=' is not supported by SequenceProxy; use '\+' instead$"
    ):
        iadd(proxy, [2])
    with pytest.raises(
        TypeError, match=r"^'\*=' is not supported by SequenceProxy; use '\*' instead$"
    ):
        imul(proxy, 2)
    assert source == [1]

    assert SequenceProxy((1,)) + (2,) == (1, 2)
    assert 'ab' + SequenceProxy('cd') == 'abcd'
    assert SequenceProxy('ab') * 2 == 'abab'
    with pytest.raises(TypeError):
        _ = proxy + (2,)
    with pytest.raises(TypeError):
        _ = SequenceProxy(range(2)) * 2


def test_nested_sequence_proxy_preserves_the_inner_proxy() -> None:
    operands: list[object] = []

    class ConcatenationProbe:
        def __getitem__(self, index: int) -> int:
            return (1,)[index]

        def __add__(self, other: object) -> list[int]:
            operands.append(other)
            return [1, 2]

    source = [2]
    inner = SequenceProxy(source)
    outer = SequenceProxy(SequenceProxy(inner))
    assert repr(outer) == 'SequenceProxy(SequenceProxy(SequenceProxy([2])))'
    assert [1] + outer == [1, 2]
    assert outer * 2 == [2, 2]
    assert hash(SequenceProxy(SequenceProxy((2,)))) == hash((2,))

    left = SequenceProxy(cast(Sequence[int], ConcatenationProbe()))
    assert left + SequenceProxy(inner) == [1, 2]
    (operand,) = operands
    assert operand is inner
    source.append(3)
    assert repr(outer) == 'SequenceProxy(SequenceProxy(SequenceProxy([2, 3])))'


@pytest.mark.parametrize(
    ('source', 'equal', 'larger'),
    [([1], [1], [1, 2]), ((1,), (1,), (1, 2))],
)
def test_sequence_proxy_delegates_all_comparisons(
    source: Sequence[int], equal: Sequence[int], larger: Sequence[int]
) -> None:
    proxy = SequenceProxy(SequenceProxy(source))
    assert proxy == equal
    assert equal == proxy
    assert proxy == SequenceProxy(equal)
    assert proxy != larger
    assert larger != proxy
    assert proxy < SequenceProxy(larger)
    assert proxy <= equal
    assert larger > proxy
    assert proxy >= equal


def test_sequence_proxy_preserves_backing_comparison_and_hash_rules() -> None:
    source = (1,)
    tuple_proxy = SequenceProxy(source)
    list_source = [1]
    list_proxy = SequenceProxy(list_source)

    assert tuple_proxy != list_proxy
    with pytest.raises(TypeError):
        _ = tuple_proxy < list_proxy
    assert hash(tuple_proxy) == hash(source)
    mapping: dict[object, str] = {source: 'value'}
    assert mapping[tuple_proxy] == 'value'
    with pytest.raises(TypeError, match='unhashable'):
        hash(list_proxy)

    list_source.append(2)
    assert list_proxy == [1, 2]


def test_proxy_comparison_passes_the_other_proxy_to_the_source() -> None:
    operands: list[object] = []

    class RecordingList(list[int]):
        def __eq__(self, other: object) -> bool:
            operands.append(other)
            return True

    class RecordingSet(set[int]):
        def __eq__(self, other: object) -> bool:
            operands.append(other)
            return True

    other_sequence = SequenceProxy([1])
    other_set = SetProxy({1})
    assert SequenceProxy(RecordingList()) == other_sequence
    assert SetProxy(RecordingSet()) == other_set
    sequence_operand, set_operand = operands
    assert sequence_operand is other_sequence
    assert set_operand is other_set


def test_sequence_proxy_matches_sequence_patterns() -> None:
    match SequenceProxy([1, 2, 3]):
        case [1, *tail]:
            assert tail == [2, 3]
        case _:
            pytest.fail('SequenceProxy did not match a sequence pattern')


@pytest.mark.parametrize('source', NATIVE_DICTS)
def test_sequence_proxy_rejects_native_dicts(source: object) -> None:
    with pytest.raises(TypeError) as error:
        SequenceProxy(cast(Sequence[int], source))
    assert str(error.value) == (
        f'SequenceProxy() argument must be a sequence, not {type(source).__name__}'
    )


if sys.version_info >= (3, 15):

    def test_sequence_proxy_rejects_frozendict_subclass_with_getitem() -> None:
        class Frozen(frozendict[int, int]):
            def __getitem__(self, key: int, /) -> int:
                return super().__getitem__(key)

        with pytest.raises(TypeError, match='argument must be a sequence, not Frozen'):
            SequenceProxy(cast(Sequence[int], Frozen({0: 1})))


@pytest.mark.parametrize('source', [0, object(), iter([])])
def test_set_proxy_rejects_unsupported_sources(source: object) -> None:
    with pytest.raises(TypeError) as error:
        SetProxy(cast(Set[int], source))
    assert str(error.value) == f'SetProxy() argument must be a set, not {type(source).__name__}'


@pytest.mark.implementation
def test_set_proxy_requires_explicit_membership() -> None:
    class Indexed:
        def __getitem__(self, index: int) -> int:
            return (1, 3, 5)[index]

    with pytest.raises(TypeError, match='argument must be a set, not Indexed'):
        SetProxy(cast(Sequence[int], Indexed()))


def test_proxy_constructors_accept_named_arguments() -> None:
    assert str(signature(SequenceProxy)) == '(sequence)'
    assert str(signature(SetProxy)) == '(set)'
    assert list(SequenceProxy(sequence=[1, 2])) == [1, 2]
    assert 1 in SetProxy(set={0, 1})
    assert list(type.__call__(SequenceProxy, sequence=[1, 2])) == [1, 2]
    assert 1 in type.__call__(SetProxy, set={0, 1})


@pytest.mark.implementation
def test_proxy_types_support_vectorcall() -> None:
    get_vectorcall = pythonapi.PyVectorcall_Function
    get_vectorcall.argtypes = (py_object,)
    get_vectorcall.restype = c_void_p
    assert get_vectorcall(SequenceProxy) is not None
    assert get_vectorcall(SetProxy) is not None


@pytest.mark.parametrize(
    ('factory', 'name', 'parameter'),
    [(SequenceProxy, 'SequenceProxy', 'sequence'), (SetProxy, 'SetProxy', 'set')],
)
@pytest.mark.parametrize(
    ('args', 'kwargs'),
    [
        ((), {}),
        ((None, None), {}),
        ((), {'source': None}),
        ((None,), {'mapping': None}),
        ((), {'mapping': None, 'other': None}),
    ],
)
@pytest.mark.parametrize(
    'check_message', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_proxy_constructor_argument_errors(
    factory: Callable[..., object],
    name: str,
    parameter: str,
    args: tuple[object, ...],
    kwargs: dict[str, object],
    check_message: bool,
) -> None:
    proxy_kwargs = {parameter if key == 'mapping' else key: value for key, value in kwargs.items()}
    with pytest.raises(TypeError) as error:
        factory(*args, **proxy_kwargs)
    if check_message:
        mapping_proxy = cast(Callable[..., object], MappingProxy)
        with pytest.raises(TypeError) as expected:
            mapping_proxy(*args, **kwargs)
        assert str(error.value) == str(expected.value).replace('mappingproxy', name).replace(
            "'mapping'", f"'{parameter}'"
        )


def test_set_proxy_delegates_hash() -> None:
    source = frozenset({1, 2})
    proxy = SetProxy(source)
    assert proxy == source
    assert hash(proxy) == hash(source) == hash(SetProxy(proxy))
    lookup: dict[object, str] = {source: 'value'}
    assert lookup[proxy] == 'value'
    folded = FrozenCaseFoldSet(['Straße'])
    assert hash(SetProxy(folded)) == hash(folded)
    with pytest.raises(TypeError):
        hash(SetProxy({1, 2}))

    class BadHash(frozenset[int]):
        def __hash__(self) -> int:
            raise ValueError('custom hash')

    with pytest.raises(ValueError, match='custom hash'):
        hash(SetProxy(BadHash([1])))


def test_proxies_delegate_str_and_keep_wrapped_repr() -> None:
    sequence = SequenceProxy('hello')
    assert str(sequence) == str(SequenceProxy(sequence)) == 'hello'
    assert repr(sequence) == "SequenceProxy('hello')"

    members = {1, 2}
    proxy = SetProxy(members)
    assert str(proxy) == str(members)
    members.add(3)
    assert str(SetProxy(proxy)) == str(proxy) == str(members)

    class DescribedSet(set[int]):
        def __str__(self) -> str:
            if not self:
                raise ValueError('custom str')
            return 'described set'

        def __repr__(self) -> str:
            return 'set repr'

    described = DescribedSet({1})
    custom = SetProxy(described)
    assert str(custom) == 'described set'
    assert repr(custom) == 'SetProxy(set repr)'
    described.clear()
    with pytest.raises(ValueError, match='custom str'):
        str(custom)


def test_set_proxy_supports_set_operations_in_both_directions() -> None:
    source = {1, 2}
    proxy = SetProxy(source)
    source.add(3)
    assert isinstance(proxy, Set)
    assert len(proxy) == 3 and 3 in proxy
    assert proxy == {1, 2, 3}
    assert proxy & {2, 4} == {2, 4} & proxy == {2}
    assert proxy | {4} == {4} | proxy == {1, 2, 3, 4}
    assert proxy ^ {2, 4} == {2, 4} ^ proxy == {1, 3, 4}
    assert proxy - {2, 4} == {1, 3}
    assert {2, 4} - proxy == {4}
    assert {1, 2} < proxy <= {1, 2, 3}
    assert {1, 2, 3, 4} > proxy >= {1, 2, 3}
    assert not hasattr(proxy, 'union')
    assert not hasattr(proxy, 'intersection')
    assert not proxy.isdisjoint([3, 4])
    assert proxy.isdisjoint(SetProxy({4}))
    assert not hasattr(proxy, 'add')


def test_set_proxy_rejects_inplace_set_operations() -> None:
    source = {1, 2}
    proxy = SetProxy(source)
    other = {2, 3}
    with pytest.raises(TypeError, match=r"^'\|=' is not supported by SetProxy; use '\|' instead$"):
        ior(proxy, other)
    with pytest.raises(TypeError, match="^'&=' is not supported by SetProxy; use '&' instead$"):
        iand(proxy, other)
    with pytest.raises(TypeError, match="^'-=' is not supported by SetProxy; use '-' instead$"):
        isub(proxy, other)
    with pytest.raises(TypeError, match=r"^'\^=' is not supported by SetProxy; use '\^' instead$"):
        ixor(proxy, other)
    assert source == {1, 2}


def test_set_proxy_preserves_backing_operator_results() -> None:
    left = SetProxy(frozenset({1, 2}))
    right = SetProxy({2, 3})
    assert type(left | right) is frozenset
    assert type(right | left) is set
    assert left - right == frozenset({1})
    assert left ^ right == frozenset({1, 3})
    with pytest.raises(TypeError):
        _ = left | cast(frozenset[int], [2, 3])


def test_nested_set_proxy_keeps_its_immediate_source() -> None:
    source = {1}
    inner = SetProxy(source)
    outer = SetProxy(inner)
    assert repr(outer) == 'SetProxy(SetProxy({1}))'
    source.add(2)
    assert outer == {1, 2}
    assert outer == SetProxy({1, 2})
    assert SetProxy({1}) < outer
    assert outer | SetProxy(SetProxy({3})) == {1, 2, 3}
    assert {3} | outer == {1, 2, 3}
    assert {2, 3} - outer == {3}
    assert not outer.isdisjoint({2})


def test_set_proxy_preserves_backing_isdisjoint_semantics() -> None:
    first, second = [1], [1]
    proxy = SetProxy(IdentitySet([first]))
    assert proxy.isdisjoint([second])
    assert not proxy.isdisjoint([first])


def test_set_proxy_isdisjoint_unwraps_the_other_proxy() -> None:
    other = {2}

    class CheckingSet(set[int]):
        def isdisjoint(self, argument: object, /) -> bool:
            assert argument is other
            return True

    assert SetProxy(CheckingSet([1])).isdisjoint(SetProxy(other))


def test_sequence_proxy_c_slot_adjusts_negative_indices_once() -> None:
    getitem = pythonapi.PySequence_GetItem
    getitem.argtypes = (py_object, c_ssize_t)
    getitem.restype = py_object

    proxy = SequenceProxy(SequenceProxy([1, 2, 3]))
    assert getitem(proxy, -1) == 3
    assert getitem(proxy, -3) == 1
    with pytest.raises(IndexError):
        getitem(proxy, -4)


@pytest.mark.implementation
def test_sequence_proxy_c_slot_reports_the_wrapped_type_on_index_error() -> None:
    class Source:
        def __getitem__(self, index: int) -> int:
            return (1,)[index]

    source = Source()
    proxy = SequenceProxy(cast(Sequence[int], source))
    delattr(Source, '__getitem__')

    getitem = pythonapi.PySequence_GetItem
    getitem.argtypes = (py_object, c_ssize_t)
    getitem.restype = py_object
    with pytest.raises(TypeError) as direct:
        getitem(source, 0)
    with pytest.raises(TypeError) as forwarded:
        getitem(proxy, 0)
    assert str(forwarded.value) == str(direct.value)


def test_proxy_ownership_is_visible_to_gc() -> None:
    class Source(list[object]):
        pass

    source = Source()
    reference = weakref.ref(source)
    proxy: SequenceProxy[object] = SequenceProxy(source)
    source.append(proxy)
    del source, proxy
    gc.collect()
    assert reference() is None


def test_identity_dict_releases_cycles() -> None:
    class Key:
        pass

    key = Key()
    reference = weakref.ref(key)
    mapping: IdentityDict[Key, object] = IdentityDict()
    mapping[key] = mapping
    del key, mapping
    gc.collect()
    assert reference() is None


def test_mapping_proxy_is_stdlib_type() -> None:
    assert MappingProxy is MappingProxyType
    backing = {'a': 1}
    proxy = MappingProxy(backing)
    backing['a'] = 2
    assert proxy['a'] == 2
    assert proxy | {'b': 3} == {'b': 3} | proxy == {'a': 2, 'b': 3}
    with pytest.raises(TypeError, match=r"use '\|' instead"):
        ior(proxy, {'b': 3})
    assert backing == {'a': 2}


def test_keyed_ordered_dict_extracts_keys_for_relative_insertions() -> None:
    mapping = KeyedOrderedDict(['abc', 'xyz'], key=lambda value: value[0])
    mapping.insert_before('x', 'def')
    mapping.insert_after('a', 'ghi')
    assert list(mapping) == ['a', 'g', 'd', 'x']
    assert list(reversed(cast(Reversible[str], mapping.values()))) == ['xyz', 'def', 'ghi', 'abc']
    mapping.move_after('a', 'x')
    assert list(mapping) == ['g', 'd', 'x', 'a']
    with pytest.raises(KeyError):
        mapping.insert_after('a', 'another')


def test_ordered_checks_keys_before_reordering() -> None:
    class Key:
        def __hash__(self) -> int:
            raise ValueError('invalid key')

    mapping: OrderedDict[object, int] = OrderedDict(a=1, b=2)
    with pytest.raises(ValueError, match='invalid key'):
        mapping.insert_before('a', Key(), 3)
    assert list(mapping.items()) == [('a', 1), ('b', 2)]


def test_identity_dict_never_calls_key_hash_or_equality() -> None:
    class Key:
        def __hash__(self) -> int:
            raise AssertionError

        def __eq__(self, other: object) -> bool:
            raise AssertionError

    first, second, unknown = Key(), Key(), Key()
    mapping = IdentityDict([(first, 1), (second, 2)])
    assert mapping[first] == 1
    assert mapping[second] == 2
    assert mapping.keys().isdisjoint([unknown])
    assert (unknown, 1) not in mapping.items()
    del mapping[first]
    assert list(mapping) == [second]


def test_proxies_preserve_source_iteration() -> None:
    source = [1, 2]
    proxy = SequenceProxy(source)
    iterator = iter(proxy)
    assert isinstance(iterator, Iterator)
    source.append(3)
    assert list(iterator) == [1, 2, 3]
    assert list(reversed(proxy)) == [3, 2, 1]

    members = {1, 2}
    member_iterator = iter(SetProxy(members))
    assert isinstance(member_iterator, Iterator)
    assert list(member_iterator) == list(members)


@pytest.mark.implementation
def test_proxies_use_source_iterator_types_and_length_hints() -> None:
    source = [1, 2]
    proxy = SequenceProxy(source)
    iterator = iter(proxy)
    source.append(3)
    assert type(iterator) is type(iter(source))
    assert length_hint(iterator) == 3
    assert type(reversed(proxy)) is type(reversed(source))

    members = {1, 2}
    member_iterator = iter(SetProxy(members))
    assert type(member_iterator) is type(iter(members))
    assert length_hint(member_iterator) == 2


def test_sequence_proxy_delegates_sequence_specific_search() -> None:
    sequence = SequenceProxy('Straße Straße')
    assert sequence.count('Straße') == 2
    assert sequence.index('Straße', 1) == 7
    assert sequence.index('Straße', 1, 13) == 7
    assert SequenceProxy([(1, 2)]).count((1, 2)) == 1


def test_sequence_proxy_forwards_extra_index_arguments() -> None:
    class Indexed(list[int]):
        def index(self, *args: object) -> int:
            return len(args)

    index = cast(Callable[..., int], SequenceProxy(Indexed([1])).index)
    assert index(1, 0, 2) == 3
    assert index(1, 0, 2, 3) == 4


def test_sequence_proxy_propagates_missing_search_methods() -> None:
    class Indexed:
        def __getitem__(self, index: int, /) -> int:
            return (2, 3, 4)[index]

        def __len__(self) -> int:
            return 3

    indexed = SequenceProxy(cast(Sequence[int], Indexed()))
    with pytest.raises(AttributeError, match='index'):
        indexed.index(3, 0, 2)
    with pytest.raises(AttributeError, match='count'):
        indexed.count(2)


@pytest.mark.parametrize('source', ['mapping', 'keys', 'values', 'items'])
@pytest.mark.parametrize('reverse', [False, True])
def test_identity_dict_iterator_pickle_preserves_remaining_content(
    source: str, reverse: bool
) -> None:
    shared = [0]
    keys = [[1], [2], [3]]
    mapping = IdentityDict.fromkeys(keys, shared)
    inputs: dict[str, Reversible[object]] = {
        'mapping': mapping,
        'keys': mapping.keys(),
        'values': mapping.values(),
        'items': mapping.items(),
    }
    values = inputs[source]
    iterator = reversed(values) if reverse else iter(values)
    expected = list(reversed(values) if reverse else values)
    assert next(iterator) == expected[0]
    restored, restored_shared = pickle.loads(pickle.dumps((iterator, shared)))
    remaining = list(restored)
    assert remaining == list(iterator) == expected[1:]
    if source == 'values':
        assert all(value is restored_shared for value in remaining)
    elif source == 'items':
        assert all(value is restored_shared for _, value in remaining)
    assert list(pickle.loads(pickle.dumps(iterator))) == []

    mapping.clear()
    empty = reversed(values) if reverse else iter(values)
    assert list(pickle.loads(pickle.dumps(empty))) == []


def test_identity_dict_iterator_pickle_does_not_consume_invalidated_iterator() -> None:
    mapping = IdentityDict(a=1)
    iterator = iter(mapping.items())
    mapping['b'] = 2
    with pytest.raises(RuntimeError, match='changed during iteration'):
        pickle.dumps(iterator)
    with pytest.raises(RuntimeError, match='changed during iteration'):
        next(iterator)


def test_identity_dictionary_views_follow_dict_protocol() -> None:
    a, b, c = object(), object(), object()
    mapping: IdentityDict[object, int] = IdentityDict([(a, 1), (b, 2)])
    keys, items, values = mapping.keys(), mapping.items(), mapping.values()
    assert isinstance(keys, KeysView)
    assert isinstance(items, ItemsView)
    assert isinstance(values, ValuesView)
    mapping[c] = 3
    assert list(reversed(keys)) == [c, b, a]
    assert list(reversed(items)) == [(c, 3), (b, 2), (a, 1)]
    assert list(reversed(values)) == [3, 2, 1]
    assert keys.mapping[c] == items.mapping[c] == values.mapping[c] == 3
    assert keys & [b] == IdentitySet([b])
    assert keys | {b} == IdentitySet([a, b, c])
    assert not ({a} - keys)
    assert keys ^ {c} == IdentitySet([a, b])
    assert keys.isdisjoint([object()])
    assert items == IdentityDict([(a, 1), (b, 2), (c, 3)]).items()
    assert items != {(a, 1), (b, 2), (c, 3)}
    assert IdentitySet([b]) < keys


class ConfiguredIdentityDict(IdentityDict[str, int]):
    __slots__ = ('token', '__dict__')

    def __init__(self, token: str) -> None:
        self.token = token
        self.metadata = [1]
        super().__init__()


def test_identity_dict_copy_and_union_preserve_subclass_entries() -> None:
    mapping = ConfiguredIdentityDict('config')
    mapping['left'] = 1
    clone = mapping.copy()
    merged = mapping | {'right': 2}
    assert type(clone) is type(merged) is ConfiguredIdentityDict
    assert list(clone.items()) == [('left', 1)]
    assert list(merged.items()) == [('left', 1), ('right', 2)]
    assert list(mapping.items()) == [('left', 1)]
    assert clone.token == merged.token == mapping.token
    assert clone.metadata is merged.metadata is mapping.metadata
    assert vars(clone) is not vars(mapping)


def test_identity_dict_copy_protocol_and_pickle_restore_subclass_state() -> None:
    mapping = ConfiguredIdentityDict('config')
    mapping['left'] = 1
    shallow = copy(mapping)
    assert shallow.metadata is mapping.metadata
    for clone in (
        shallow,
        deepcopy(mapping),
        *(
            pickle.loads(pickle.dumps(mapping, protocol))
            for protocol in range(pickle.HIGHEST_PROTOCOL + 1)
        ),
    ):
        assert type(clone) is ConfiguredIdentityDict
        assert list(clone.items()) == [('left', 1)]
        assert clone.token == 'config'
        assert clone.metadata == [1]


def test_identity_dict_shallow_copies_restore_read_only_slot() -> None:
    class ReadOnlyConfig(IdentityDict[str, int]):
        __slots__ = ('token',)

        def __init__(self, token: object) -> None:
            object.__setattr__(self, 'token', token)
            super().__init__()

        def __setattr__(self, name: str, value: object) -> None:
            raise AttributeError('read-only configuration')

    token = object()
    mapping = ReadOnlyConfig(token)
    mapping['left'] = 1
    shallow, copied, merged = mapping.copy(), copy(mapping), mapping | {'right': 2}
    for clone in (shallow, copied, merged):
        assert type(clone) is ReadOnlyConfig
        assert getattr(clone, 'token') is token
        with pytest.raises(AttributeError, match='read-only configuration'):
            setattr(clone, 'token', object())
    assert list(shallow.items()) == list(copied.items()) == list(mapping.items()) == [('left', 1)]
    assert list(merged.items()) == [('left', 1), ('right', 2)]


def test_identity_items_membership_uses_stored_values() -> None:
    class VirtualValues(IdentityDict[object, int]):
        def __getitem__(self, key: object, /) -> int:
            return 9

    key = object()
    items = VirtualValues([(key, 7)]).items()
    assert list(items) == [(key, 7)]
    assert (key, 7) in items
    assert (key, 9) not in items
    assert (object(), 9) not in items


@pytest.mark.parametrize('value', [1, 2])
def test_identity_items_difference_and_xor_use_left_snapshot(value: int) -> None:
    key = object()
    mapping: IdentityDict[object, int] = IdentityDict([(key, 1)])

    def other() -> Iterator[tuple[object, int]]:
        mapping[key] = 2
        yield key, value
        yield key, value

    assert mapping.items() - other() == (set() if value == 1 else {(key, 1)})
    mapping[key] = 1
    assert mapping.items() ^ other() == (set() if value == 1 else {(key, 1), (key, 2)})


def test_identity_items_xor_cancels_matching_unhashable_entries() -> None:
    key: list[int] = []
    left: IdentityDict[object, object] = IdentityDict([(key, [])])
    right: IdentityDict[object, object] = IdentityDict([(key, []), ('extra', 1)])
    assert left.items() ^ right.items() == {('extra', 1)}


def test_identity_keys_algebra_preserves_identity() -> None:
    x = tuple([1])
    y = tuple([1])
    assert x == y and x is not y
    left = IdentityDict([(x, 0)]).keys()
    right = IdentityDict([(y, 0)]).keys()
    both = IdentityDict([(x, 0), (y, 1)]).keys()
    native = {x}
    assert left.isdisjoint(right)
    assert left != right and left != native and native != left and right != native
    assert left == IdentitySet([x]) and IdentitySet([x]) == left
    assert left < both and both > IdentitySet([x])
    for view in (left, right):
        with pytest.raises(TypeError):
            _ = native < view
        with pytest.raises(TypeError):
            _ = view >= native
    assert not (left & right)
    keys = IdentitySet([x, y])
    assert keys == both and both == keys
    assert keys > left and left < keys
    assert left & keys == keys & left == IdentitySet([x])
    assert left & [y, x] == [y, x] & left == IdentitySet([x])
    assert left - right == IdentitySet([x])
    assert {y} - left == IdentitySet([y])
    assert left ^ right == right ^ left == IdentitySet([x, y])
    assert both | set() == IdentitySet([x, y])
    assert IdentitySet([x]) | right == IdentitySet([x, y])


def test_identity_items_difference_distinguishes_equal_keys() -> None:
    x, y = tuple([1]), tuple([1])
    a = IdentityDict([(x, 0)])
    b = IdentityDict([(y, 0)])
    left, right, foreign = a.items(), b.items(), {(y, 0)}
    assert left != {(x, 0)} and {(x, 0)} != left
    with pytest.raises(TypeError):
        _ = left <= foreign
    assert left.isdisjoint(right)
    assert not (left & right)
    assert left - right == set(left)
    assert right - left == set(right)
    assert left ^ right == right ^ left == set(left)
    assert left - foreign == set(left)
    assert foreign - left == foreign
    assert left ^ foreign == foreign ^ left == set(left)
    assert next(iter(a.items() - b.items()))[0] is x
    assert a.items() - [(x, 1)] == {(x, 0)}


def test_identity_view_difference_cancels_before_hashing() -> None:
    key: list[int] = []
    a: IdentityDict[object, object] = IdentityDict([(key, []), ('extra', 1)])
    b: IdentityDict[object, object] = IdentityDict([(key, [])])

    assert a.keys() - b.keys() == a.keys() - [key, key] == IdentitySet(['extra'])
    assert a.items() - b.items() == a.items() - [(key, []), (key, [])] == {('extra', 1)}
    assert not ([key] - a.keys())
    assert not ([(key, [])] - a.items())
    assert a.keys() ^ [key, key] == IdentitySet(['extra'])
    assert a.items() ^ [(key, []), (key, [])] == {('extra', 1)}
    with pytest.raises(TypeError, match='unhashable'):
        _ = b.items() - [object()]
    assert b.keys() - [object()] == IdentitySet([key])


def test_identity_views_keep_mixed_reflected_subtraction_and_xor() -> None:
    key = tuple([1])
    items = IdentityDict([(key, 2)]).items()
    keys = IdentityDict([(key, 3)]).keys()
    keys_difference = keys - items
    items_difference = items - keys
    assert type(keys_difference) is IdentitySet
    assert next(iter(keys_difference)) is key
    assert type(items_difference) is set
    assert items_difference == {(key, 2)}

    keys_xor = keys ^ items
    assert type(keys_xor) is IdentitySet
    assert key in keys_xor
    assert set(keys_xor) == {key, (key, 2)}

    reflected_items_difference = getattr(items, '__rsub__')(keys)
    reflected_items_xor = getattr(items, '__rxor__')(keys)
    assert type(reflected_items_difference) is type(reflected_items_xor) is set
    assert reflected_items_difference == {key}
    assert reflected_items_xor == {key, (key, 2)}
    reflected_keys_difference = getattr(keys, '__rsub__')(items)
    reflected_keys_xor = getattr(keys, '__rxor__')(items)
    assert type(reflected_keys_difference) is type(reflected_keys_xor) is IdentitySet
    assert set(reflected_keys_difference) == {(key, 2)}
    assert key in reflected_keys_xor
    assert set(reflected_keys_xor) == {key, (key, 2)}


def test_ordered_adjacent_move_does_not_invalidate_iterator() -> None:
    mapping = OrderedDict(a=1, b=2, c=3, d=4)
    iterator = iter(mapping)
    assert next(iterator) == 'a'
    mapping.move_before('c', 'd')
    mapping.move_after('d', 'c')
    mapping.move_after('b', 'a')
    assert list(iterator) == ['b', 'c', 'd']


def test_ordered_node_index_handles_hash_collisions_and_deletion() -> None:
    class Key:
        def __init__(self, value: int) -> None:
            self.value = value

        def __hash__(self) -> int:
            return 0

        def __eq__(self, other: object) -> bool:
            return isinstance(other, Key) and self.value == other.value

    keys = [Key(i) for i in range(32)]
    mapping = OrderedDict.fromkeys(keys, 0)
    for key in keys[::2]:
        del mapping[Key(key.value)]
    for key in keys[::2]:
        mapping.insert_before(Key(31), key, key.value)
    mapping.move_after(Key(9), Key(31))
    assert list(mapping) == [key for key in keys[1:31:2] if key.value != 9] + [
        *keys[::2],
        keys[31],
        keys[9],
    ]
    assert next(iter(mapping)) is keys[1]


def test_identity_table_can_copy_after_widening_indices() -> None:
    # More than two thirds of 2**15 entries requires four-byte indices.
    keys = [object() for _ in range(22_000)]
    mapping = IdentityDict((key, i) for i, key in enumerate(keys))
    copied = mapping.copy()
    for i, key in enumerate(keys):
        assert copied[key] == i
    assert list(copied) == keys


def test_identity_table_preserves_order_through_compaction_and_lifo_pop() -> None:
    keys = [[i] for i in range(256)]
    mapping = IdentityDict((key, i) for i, key in enumerate(keys))
    for key in keys[::2]:
        del mapping[key]
    for i, key in enumerate(keys[::2]):
        mapping[key] = i
    order = keys[1::2] + keys[::2]
    assert all(left is right for left, right in zip(mapping, order, strict=True))
    assert all(
        left is right for left, right in zip(reversed(mapping), reversed(order), strict=True)
    )

    for key in reversed(order):
        assert mapping.popitem()[0] is key
    with pytest.raises(KeyError):
        mapping.popitem()

    for key in keys:
        mapping[key] = 0
    assert list(mapping.values()) == [0] * len(keys)


def test_identity_iterators_observe_value_replacement_and_check_structural_changes() -> None:
    keys = [object() for _ in range(3)]
    mapping = IdentityDict((key, i) for i, key in enumerate(keys))
    values = iter(mapping.values())
    assert next(values) == 0
    mapping[keys[1]] = 10
    assert next(values) == 10

    iterator = iter(mapping.items())
    del mapping[keys[0]]
    mapping[keys[0]] = 20
    with pytest.raises(RuntimeError, match='changed during iteration'):
        next(iterator)


def test_identity_clear_can_be_reentered_by_value_finalizer() -> None:
    mapping: IdentityDict[object, object] = IdentityDict()
    survivor = object()

    class Value:
        def __del__(self) -> None:
            mapping[survivor] = 'finalized'

    mapping[object()] = Value()
    mapping.clear()
    assert list(mapping.items()) == [(survivor, 'finalized')]


def test_identity_setdefault_reuses_deleted_slots_without_changing_order() -> None:
    keys = [[0] for _ in range(64)]
    default = object()
    mapping = IdentityDict((key, default) for key in keys)
    removed = keys[::2]
    for key in removed:
        del mapping[key]
    for key in keys[1::2]:
        assert mapping.setdefault(key, object()) is default
    for key in removed:
        assert mapping.setdefault(key, default) is default
    assert list(map(id, mapping)) == list(map(id, keys[1::2] + removed))


def test_identity_compact_copy_owns_entries_and_keeps_source_order() -> None:
    keys = [[0] for _ in range(64)]
    members = [object() for _ in keys]
    original = IdentityDict(zip(keys, members, strict=True))
    copied = original.copy()
    assert next(iter(copied)) is keys[0]
    assert list(copied.values()) == members
    original.clear()
    assert list(map(id, copied)) == list(map(id, keys))
    assert list(copied.values()) == members


def test_proxy_module_exports_the_public_types() -> None:
    from collex import proxy

    assert proxy.MappingProxy is MappingProxy
    assert proxy.SequenceProxy is SequenceProxy
    assert proxy.SetProxy is SetProxy
    assert issubclass(proxy.SequenceProxy, Sequence)
    assert issubclass(proxy.SetProxy, Set)
