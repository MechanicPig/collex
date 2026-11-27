from collections.abc import Iterator, MutableSet
from copy import copy
from pickle import dumps, loads

import pytest

from collex import IdentitySet, SetProxy


def test_identity_set_keeps_equal_unhashable_objects_separate() -> None:
    first, second, missing = [1], [1], [1]
    values = IdentitySet([first, second, first])
    assert isinstance(values, MutableSet)
    assert len(values) == 2
    assert first in values and second in values and missing not in values
    assert next(iter(values)) is first
    assert next(reversed(values)) is second
    assert IdentitySet([first]) != IdentitySet([second])
    assert values == IdentitySet([second, first])
    assert repr(values) == 'IdentitySet([[1], [1]])'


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
    assert right < left
    assert left.isdisjoint([Item()])


def test_identity_set_mutations_preserve_insertion_order() -> None:
    first, second, third, missing = [0], [0], [0], [0]
    values = IdentitySet([first, second])
    iterator = iter(values)
    values.add(first)
    assert next(iterator) is first
    values.add(third)
    with pytest.raises(RuntimeError, match='changed during iteration'):
        next(iterator)

    values.discard(missing)
    with pytest.raises(KeyError) as error:
        values.remove(missing)
    assert error.value.args[0] is missing
    values.remove(first)
    values.update([first], [second])
    assert list(map(id, values)) == list(map(id, (second, third, first)))
    assert values.pop() is first
    values.clear()
    with pytest.raises(KeyError):
        values.pop()


def test_identity_set_operators_preserve_left_to_right_order() -> None:
    a, b, c, d = [1], [1], [1], [1]
    left = IdentitySet([a, b, c])
    right = IdentitySet([c, b, d])

    assert list(map(id, left | right)) == list(map(id, (a, b, c, d)))
    assert list(map(id, left & right)) == list(map(id, (b, c)))
    assert list(map(id, left - right)) == [id(a)]
    assert list(map(id, left ^ right)) == [id(a), id(d)]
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
    assert list(map(id, values)) == list(map(id, (b, d)))
    values.difference_update([d])
    assert list(values) == [b]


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
    assert {b} | values == IdentitySet([b, a])
    assert {b} - values == IdentitySet([b])
    assert values <= {a, b}
    assert values != {a}
    assert (SetProxy(values) | {b}) == IdentitySet([a, b])


def test_identity_set_copy_and_pickle_support_self_membership() -> None:
    members: IdentitySet[object] = IdentitySet()
    members.add(members)
    assert repr(members) == 'IdentitySet([...])'
    copied = copy(members)
    assert next(iter(copied)) is members
    restored = loads(dumps(members))
    assert isinstance(restored, IdentitySet)
    assert next(iter(restored)) is restored


def test_identity_set_subset_and_intersection_stop_after_matching_all() -> None:
    a, b = object(), object()
    values = IdentitySet([a, b])

    def keys() -> Iterator[object]:
        yield b
        yield a
        raise AssertionError('all members have already matched')

    assert values.issubset(keys())
    assert list(values.intersection(keys())) == [a, b]
