import operator
from collections.abc import Callable, Iterator, MutableSet
from copy import copy
from pickle import dumps, loads
from sys import getsizeof
from types import NotImplementedType
from weakref import ref

import pytest

from collex import IdentityDict, IdentitySet, SetProxy


def test_identity_set_keeps_equal_unhashable_objects_separate() -> None:
    first, second, missing = [1], [1], [1]
    values = IdentitySet([first, second, first])
    assert issubclass(IdentitySet, MutableSet)
    assert isinstance(values, MutableSet)
    assert len(values) == 2
    assert first in values and second in values and missing not in values
    assert set(map(id, values)) == {id(first), id(second)}
    assert not hasattr(values, '__reversed__')
    assert IdentitySet([first]) != IdentitySet([second])
    assert values == IdentitySet([second, first])
    rebuilt = eval(repr(values), {'__builtins__': {}, 'IdentitySet': IdentitySet})
    assert type(rebuilt) is IdentitySet
    assert list(rebuilt) == [[1], [1]]


def test_identity_set_does_not_call_hash_or_equality() -> None:
    class Item:
        def __hash__(self) -> int:
            raise AssertionError

        def __eq__(self, other: object, /) -> bool:
            raise AssertionError

    a, b = Item(), Item()
    left = IdentitySet([a, b])
    right = IdentitySet([b])
    assert left & right == right
    assert left ^ right == IdentitySet([a])
    view = IdentityDict.fromkeys([b]).keys()
    left_view = IdentityDict.fromkeys([a, b]).keys()
    assert left ^ view == view ^ left == left_view ^ view == IdentitySet([a])
    assert right < left
    assert left.isdisjoint([Item()])


def test_identity_set_sequence_updates_keep_identity_across_growth() -> None:
    keys = [[1] for _ in range(128)]
    members = IdentitySet(keys[:64] * 2)
    for key in keys[:64:2]:
        members.remove(key)
    members.update(tuple(keys[64:]))
    assert set(map(id, members)) == set(map(id, keys[1:64:2] + keys[64:]))

    class Members(list[list[int]]):
        def __iter__(self) -> Iterator[list[int]]:
            yield keys[0]

    assert IdentitySet(Members(keys)) == IdentitySet((keys[0],))


def test_identity_set_mutations_and_iterator_invalidation() -> None:
    first, second, third, missing = [0], [0], [0], [0]
    values = IdentitySet([first, second])
    iterator = iter(values)
    values.add(first)
    assert next(iterator) in IdentitySet([first, second])
    values.add(third)
    with pytest.raises(RuntimeError, match='changed size during iteration'):
        next(iterator)

    values.discard(missing)
    with pytest.raises(KeyError) as error:
        values.remove(missing)
    assert error.value.args[0] is missing
    values.remove(first)
    values.update([first], [second])
    expected = {id(first), id(second), id(third)}
    assert set(map(id, values)) == expected
    popped = values.pop()
    assert id(popped) in expected
    assert set(map(id, values)) == expected - {id(popped)}
    assert values.clear() is None
    with pytest.raises(KeyError):
        values.pop()


def test_identity_set_operators_match_identities() -> None:
    a, b, c, d = [1], [1], [1], [1]
    left = IdentitySet([a, b, c])
    right = IdentitySet([c, b, d])

    assert left | right == IdentitySet([a, b, c, d])
    assert left & right == IdentitySet([b, c])
    assert left - right == IdentitySet([a])
    assert left ^ right == IdentitySet([a, d])
    assert (left & right) < left
    assert left >= IdentitySet([b])
    assert not left.isdisjoint(iter([d, c]))
    assert left.issubset(iter([d, a, a, c, b]))
    assert left.issuperset(iter([c, a]))


def test_identity_set_named_operations_accept_iterables() -> None:
    a, b, c, d = [1], [1], [1], [1]
    values = IdentitySet([a, b, c])
    assert values.union([c, d], [a]) == IdentitySet([a, b, c, d])
    assert values.intersection([c, b], [a, b]) == IdentitySet([b])
    assert values.difference([b], [c]) == IdentitySet([a])
    assert values.symmetric_difference(iter([b, d])) == IdentitySet([a, c, d])

    values.intersection_update([b, c])
    values.symmetric_difference_update([c, d])
    assert values == IdentitySet([b, d])
    values.difference_update([d])
    assert next(iter(values)) is b and len(values) == 1


def test_identity_set_inplace_operators_return_the_receiver() -> None:
    a, b, c = [1], [1], [1]
    values = IdentitySet([a])
    alias = values
    values |= IdentitySet([b, c])
    values &= IdentitySet([a, b])
    values ^= IdentitySet([b, c])
    values -= IdentitySet([a])
    assert values is alias
    assert list(values)[0] is c
    assert len(values) == 1


def test_identity_set_interoperates_with_set_operands_and_proxy() -> None:
    a, b = object(), object()
    values = IdentitySet([a])
    assert values | {b} == IdentitySet([a, b])
    assert values & {a, b} == IdentitySet([a])
    assert values - {b} == IdentitySet([a])
    assert values ^ {a, b} == IdentitySet([b])
    assert values != {a}
    with pytest.raises(TypeError):
        operator.le(values, {a, b})
    with pytest.raises(TypeError):
        operator.ge(frozenset({a, b}), values)
    assert (SetProxy(values) | {b}) == IdentitySet([a, b])


@pytest.mark.parametrize('factory', [set, frozenset])
@pytest.mark.parametrize(
    ('name', 'binary', 'inplace'),
    [
        ('__ror__', operator.or_, operator.ior),
        ('__rand__', operator.and_, operator.iand),
        ('__rsub__', operator.sub, operator.isub),
        ('__rxor__', operator.xor, operator.ixor),
    ],
)
def test_identity_set_declines_reflected_operators(
    factory: Callable[[list[object]], object],
    name: str,
    binary: Callable[[object, object], object],
    inplace: Callable[[object, object], object],
) -> None:
    a, b = object(), object()
    left = factory([a])
    right = IdentitySet([b])
    reflected = getattr(right, name)
    assert reflected(left) is NotImplemented
    identity_left = IdentitySet([a, b])
    assert reflected(identity_left) == binary(identity_left, right)
    with pytest.raises(TypeError):
        binary(left, right)
    with pytest.raises(TypeError):
        inplace(left, right)
    assert left == factory([a])


def test_identity_set_reflected_dispatch_for_subclasses() -> None:
    class Inherited(IdentitySet[object]):
        pass

    class Forward(IdentitySet[object]):
        def __and__(self, other: object, /) -> NotImplementedType:  # pyright: ignore[reportIncompatibleMethodOverride]
            return NotImplemented

    marker = object()

    class Reflected(IdentitySet[object]):
        def __rand__[S](self, other: IdentitySet[S], /) -> IdentitySet[object]:  # pyright: ignore[reportIncompatibleMethodOverride]
            return IdentitySet([marker])

    key = object()
    left, right = Forward([key]), Inherited([key])
    result = operator.and_(left, right)
    assert type(result) is IdentitySet
    assert result == IdentitySet([key])
    assert left.__and__(right) is NotImplemented
    assert IdentitySet([key]) & Reflected([key]) == IdentitySet([marker])


def test_identity_set_copy_and_pickle_support_self_membership() -> None:
    members: IdentitySet[object] = IdentitySet()
    members.add(members)
    assert repr(members) == 'IdentitySet([IdentitySet(...)])'
    copied = copy(members)
    assert next(iter(copied)) is members
    restored = loads(dumps(members))
    assert isinstance(restored, IdentitySet)
    assert next(iter(restored)) is restored


def test_identity_set_subset_and_intersection_stop_after_matching_all() -> None:
    # The current iterable path stops as soon as every receiver member has matched.
    a, b = object(), object()
    values = IdentitySet([a, b])

    def keys() -> Iterator[object]:
        yield b
        yield a
        raise AssertionError('all members have already matched')

    assert values.issubset(keys())
    assert values.intersection(keys()) == values


def test_identity_set_keeps_members_across_growth_and_deleted_slots() -> None:
    keys = [[0] for _ in range(512)]
    values = IdentitySet(keys[:256])
    for key in keys[:256:2]:
        values.remove(key)
    values.update(keys[256:])
    expected = {id(key) for key in keys[1:256:2] + keys[256:]}
    assert set(map(id, values)) == expected

    while values:
        expected.remove(id(values.pop()))
    assert not expected
    values.update(keys)
    assert set(map(id, values)) == set(map(id, keys))


def test_identity_set_inplace_operations_exchange_inline_and_heap_tables() -> None:
    keys = [object() for _ in range(128)]
    values = IdentitySet(keys)
    reference = ref(values)
    values.intersection_update(keys[:2])
    assert reference() is values
    assert set(map(id, values)) == set(map(id, keys[:2]))

    values.symmetric_difference_update(keys[2:])
    assert set(map(id, values)) == set(map(id, keys))
    values.clear()
    assert not values
    values.add(keys[0])
    assert values.pop() is keys[0]


@pytest.mark.parametrize('factory', [set, IdentitySet])
def test_set_iterators_check_size_and_keep_invalidated_state(
    factory: Callable[[list[object]], set[object] | IdentitySet[object]],
) -> None:
    a, b, c = object(), object(), object()
    values = factory([a, b])
    iterator = iter(values)
    values.remove(a)
    values.add(c)
    assert all(member in values for member in iterator)

    iterator = iter(values)
    values.add(a)
    with pytest.raises(RuntimeError, match='changed size during iteration'):
        next(iterator)
    values.remove(a)
    with pytest.raises(RuntimeError, match='changed size during iteration'):
        next(iterator)


@pytest.mark.parametrize('factory', [set, IdentitySet])
def test_difference_update_removes_yielded_values_before_an_iterator_error(
    factory: Callable[[list[object]], set[object] | IdentitySet[object]],
) -> None:
    a, b = object(), object()
    values = factory([a, b])

    def keys() -> Iterator[object]:
        yield a
        raise ValueError('failed input')

    with pytest.raises(ValueError, match='failed input'):
        values.difference_update(keys())
    assert a not in values
    assert b in values


@pytest.mark.parametrize('factory', [set, IdentitySet])
def test_intersection_uses_the_live_receiver_during_iteration(
    factory: Callable[[list[object]], set[object] | IdentitySet[object]],
) -> None:
    a, b = object(), object()
    values = factory([a])

    def keys() -> Iterator[object]:
        values.remove(a)
        values.add(b)
        yield b

    result = values.intersection(keys())
    assert len(result) == 1 and b in result


@pytest.mark.parametrize('factory', [set, IdentitySet])
def test_empty_intersection_still_consumes_the_iterable(
    factory: Callable[[list[object]], set[object] | IdentitySet[object]],
) -> None:
    values = factory([])

    def keys() -> Iterator[object]:
        yield object()
        raise ValueError('failed input')

    with pytest.raises(ValueError, match='failed input'):
        values.intersection(keys())


def test_empty_identity_set_operations_after_deleting_all_keys() -> None:
    keys = [object() for _ in range(512)]
    empty = IdentitySet(keys)
    for key in keys:
        empty.remove(key)

    occupied = IdentitySet(keys)
    view = IdentityDict.fromkeys(keys).keys()
    assert empty <= occupied and empty <= view
    assert empty.isdisjoint(view) and view.isdisjoint(empty)
    assert not (empty & occupied) and not (occupied & empty)
    assert not (empty & view) and not (view & empty)
    assert not (empty & set(keys))
    assert not (empty - view)


def test_set_iterator_pickling_preserves_the_remaining_members() -> None:
    values = IdentitySet([1, 2, 3])
    iterator = iter(values)
    consumed = next(iterator)
    restored = loads(dumps(iterator))
    assert set(restored) == set(iterator) == {1, 2, 3} - {consumed}


def test_identity_set_shallow_copy_preserves_subclass_state() -> None:
    class TaggedSet(IdentitySet[object]):
        label: str

    a = object()
    values = TaggedSet([a])
    values.label = 'tag'
    copied = copy(values)
    assert isinstance(copied, TaggedSet)
    assert copied.label == 'tag'
    assert a in copied
    assert type(values.copy()) is IdentitySet


def test_builtin_set_operands_use_stored_members() -> None:
    class HiddenSet(set[object]):
        def __iter__(self) -> Iterator[object]:
            return iter(())

    a, b = object(), object()
    other = HiddenSet([a])
    values = IdentitySet([a, b])
    assert values.intersection(other) == IdentitySet([a])
    assert values.difference(other) == IdentitySet([b])
    assert values.issuperset(other)
    assert IdentitySet(other) == IdentitySet([a])


@pytest.mark.implementation
def test_identity_set_reduce_uses_a_member_list_for_ordinary_sets() -> None:
    values = IdentitySet([1, 2])
    cls, args, state = values.__reduce__()
    assert cls is IdentitySet
    assert len(args) == 1 and isinstance(args[0], list)
    assert set(args[0]) == {1, 2}
    assert state is None


def test_identity_set_native_bulk_operations_handle_deleted_slots_and_asymmetric_sizes() -> None:
    keys = [object() for _ in range(512)]
    left = IdentitySet(keys[:64])
    right = IdentitySet(keys[32:])
    right.remove(keys[63])

    left.update(right)
    assert left == IdentitySet(keys)
    left = IdentitySet(keys[:48])
    right.difference_update(keys[:32])
    left.difference_update(right)
    assert left == IdentitySet(keys[:32])
    assert left.isdisjoint(right)
    assert right.isdisjoint(left)


def test_identity_set_and_keys_view_share_native_operations() -> None:
    keys = [[i % 3] for i in range(64)]
    mapping = IdentityDict.fromkeys(keys)
    del mapping[keys[1]]
    view = mapping.keys()
    small = IdentitySet(keys[:3])
    missing = IdentitySet([keys[1]])

    assert small.difference(view) == small - view == missing
    assert view - small == IdentitySet(keys[3:])
    assert not small.isdisjoint(view) and not view.isdisjoint(small)
    assert missing.isdisjoint(view) and view.isdisjoint(missing)
    assert small.symmetric_difference(view) == small ^ view == IdentitySet(keys[1:2] + keys[3:])
    assert view ^ small == small ^ view

    constructed = IdentitySet(view)
    updated = missing.copy()
    updated.update(view)
    assert constructed == view
    assert updated == IdentitySet(keys)

    existing = small.copy()
    small.difference_update(view)
    assert small == missing
    existing.symmetric_difference_update(view)
    assert existing == IdentitySet(keys[1:2] + keys[3:])


def test_keys_view_native_scan_ignores_reentrant_mapping_contains() -> None:
    calls: list[int] = []

    class ReentrantDict(IdentityDict[object, None]):
        def __contains__(self, key: object, /) -> bool:
            calls.append(len(self.keys()))
            return False

    key = object()
    mapping = ReentrantDict.fromkeys([key, *(object() for _ in range(64))])
    assert key not in mapping
    assert calls == [65]
    calls.clear()

    view = mapping.keys()
    source_view = IdentityDict.fromkeys([key]).keys()
    small = IdentitySet([key])
    assert small & view == small
    assert source_view & view == small
    assert not (small - view)
    assert not small.isdisjoint(view)
    assert small < view
    assert source_view < view
    expected = IdentitySet(view) - small
    assert small ^ view == view ^ small == source_view ^ view == expected
    assert small.symmetric_difference(view) == expected
    assert key in view
    small.difference_update(view)
    assert not small
    assert calls == []


@pytest.mark.parametrize(
    'check_capacity', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_native_symmetric_difference_returns_independent_sets(check_capacity: bool) -> None:
    keys = [[i] for i in range(10_000)]
    a, b = IdentitySet(keys), IdentitySet(keys)
    d1, d2 = IdentityDict.fromkeys(keys), IdentityDict.fromkeys(keys)
    v1, v2, alias = d1.keys(), d2.keys(), d1.keys()
    assert v1 is not alias
    for result in (a ^ a, a ^ b, a ^ v1, v1 ^ a, v1 ^ v2, v1 ^ alias, a.symmetric_difference(v1)):
        assert type(result) is IdentitySet
        assert not result
        if check_capacity:
            assert getsizeof(result) == getsizeof(IdentitySet())
        result.add(keys[0])
        assert len(result) == 1

    unique = [0]
    other = IdentityDict.fromkeys([*keys, unique]).keys()
    for result in (a ^ other, other ^ a, v1 ^ other, a.symmetric_difference(other)):
        assert len(result) == 1
        assert next(iter(result)) is unique
        if check_capacity:
            assert getsizeof(result) == getsizeof(IdentitySet([unique]))
    assert len(a) == len(b) == len(d1) == len(d2) == 10_000
    assert list(d1) == keys and list(d2) == keys
    assert {id(key) for key in a} == {id(key) for key in b} == {id(key) for key in keys}


@pytest.mark.implementation
def test_native_symmetric_difference_reserves_for_size_difference() -> None:
    common = [[0] for _ in range(8)]
    distinct = [[0] for _ in range(100)]
    keys = common + distinct
    expected = IdentitySet(IdentityDict.fromkeys(distinct).keys())
    for left in (IdentitySet(common), IdentityDict.fromkeys(common).keys()):
        for right in (IdentitySet(keys), IdentityDict.fromkeys(keys).keys()):
            for result in (left ^ right, right ^ left):
                assert result == expected
                assert getsizeof(result) <= getsizeof(expected)
    assert IdentitySet(common).symmetric_difference(IdentityDict.fromkeys(keys).keys()) == expected


@pytest.mark.parametrize(
    'check_capacity', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_identity_set_constructs_and_updates_from_sparse_view(check_capacity: bool) -> None:
    class NativeOnlyDict(IdentityDict[object, None]):
        def __len__(self) -> int:
            raise AssertionError

        def __iter__(self) -> Iterator[object]:
            raise AssertionError

        def __contains__(self, key: object, /) -> bool:
            raise AssertionError

    keys = [object() for _ in range(10_000)]
    mapping = (NativeOnlyDict if check_capacity else IdentityDict).fromkeys(keys)
    for key in keys[:-1]:
        del mapping[key]
    view = mapping.keys()
    expected = IdentitySet(keys[-1:])
    result = IdentitySet(view)
    updated: IdentitySet[object] = IdentitySet()
    updated.update(view)
    for members in (result, updated):
        assert members == expected
        if check_capacity:
            assert getsizeof(members) == getsizeof(expected)


@pytest.mark.parametrize(
    'left_indices,right_indices',
    [
        ((), ()),
        ((), (0,)),
        ((0, 1), (1, 2)),
        ((0, 1), (2, 3)),
        ((0,), tuple(range(256))),
    ],
)
def test_native_symmetric_difference_skips_deleted_entries(
    left_indices: tuple[int, ...], right_indices: tuple[int, ...]
) -> None:
    keys = [[0] for _ in range(512)]
    left_set, right_set = IdentitySet(keys), IdentitySet(keys)
    left_mapping, right_mapping = IdentityDict.fromkeys(keys), IdentityDict.fromkeys(keys)
    for i, key in enumerate(keys):
        if i not in left_indices:
            left_set.remove(key)
            del left_mapping[key]
        if i not in right_indices:
            right_set.remove(key)
            del right_mapping[key]
    expected = {id(keys[i]) for i in set(left_indices) ^ set(right_indices)}
    for left in (left_set, left_mapping.keys()):
        for right in (right_set, right_mapping.keys()):
            assert {id(key) for key in left ^ right} == expected


@pytest.mark.parametrize('operand', ['set', 'keys', 'iterable'])
@pytest.mark.parametrize(
    'check_capacity', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_identity_set_inplace_xor_matches_identity_model_through_growth(
    operand: str, check_capacity: bool
) -> None:
    keys = [[0] for _ in range(512)]
    values = IdentitySet(keys[:256])
    before = getsizeof(values) if check_capacity else 0
    for key in keys[:255]:
        values.remove(key)
    if check_capacity:
        assert getsizeof(values) == before

    expected = {id(keys[255])}
    for toggled in (keys[255:256], keys[255:256], keys[254:257], keys[::2], keys[1::2], keys[:12]):
        alias = values
        if operand == 'set':
            values ^= IdentitySet(toggled)
        elif operand == 'keys':
            values ^= IdentityDict.fromkeys(toggled).keys()
        else:
            values.symmetric_difference_update(iter(toggled + toggled))
        expected ^= set(map(id, toggled))
        assert values is alias
        assert set(map(id, values)) == expected
    if check_capacity:
        assert getsizeof(values) > before


@pytest.mark.parametrize('operand', ['set', 'keys', 'iterable'])
@pytest.mark.parametrize(
    'check_capacity', [False, pytest.param(True, marks=pytest.mark.implementation)]
)
def test_identity_set_inplace_xor_from_small_set(operand: str, check_capacity: bool) -> None:
    keys = [[0] for _ in range(8)]
    values = IdentitySet(keys[:4])
    alias = values
    before = getsizeof(values) if check_capacity else 0
    if operand == 'set':
        values ^= IdentitySet(keys[4:])
    elif operand == 'keys':
        values ^= IdentityDict.fromkeys(keys[4:]).keys()
    else:
        values.symmetric_difference_update(key for key in keys[4:] * 2)
    assert values is alias
    assert set(map(id, values)) == set(map(id, keys))
    if check_capacity:
        assert getsizeof(values) > before


def test_identity_set_inplace_xor_consumes_reentrant_iterable_before_toggling() -> None:
    first, second, added = object(), object(), object()
    values = IdentitySet([first])

    def keys() -> Iterator[object]:
        yield first
        assert first in values
        values.add(added)
        yield second
        yield second

    values.symmetric_difference_update(keys())
    assert values == IdentitySet([added, second])


def test_identity_set_inplace_xor_finalizer_observes_the_result() -> None:
    # The temporary operand currently releases its last reference after toggling.
    retained = object()
    replacement = object()
    values: IdentitySet[object] = IdentitySet()
    observed: list[set[int]] = []

    class Member:
        def __del__(self) -> None:
            observed.append(set(map(id, values)))
            values.add(replacement)

    member = Member()
    values.add(member)
    reference = ref(member)
    del member

    def keys() -> Iterator[object]:
        key = reference()
        assert key is not None
        yield key
        yield retained

    values.symmetric_difference_update(keys())
    assert reference() is None
    assert observed == [{id(retained)}]
    assert values == IdentitySet([retained, replacement])


def test_identity_set_difference_keeps_finalizer_changes_from_an_iterable() -> None:
    # The iterable currently releases the removed member before the update returns.
    values: IdentitySet[object] = IdentitySet()
    replacement = object()

    class Member:
        def __del__(self) -> None:
            values.add(replacement)

    member = Member()
    values.add(member)
    reference = ref(member)
    del member

    def removed() -> Iterator[object]:
        item = reference()
        assert item is not None
        yield item

    values.difference_update(removed())
    assert reference() is None
    assert values == IdentitySet([replacement])
