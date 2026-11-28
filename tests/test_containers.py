import operator
from collections import UserDict
from collections.abc import Callable, Iterator, Set as AbstractSet
from dataclasses import dataclass

import pytest

from collex import (
    CaseFoldDict,
    CaseFoldSet,
    FrozenCaseFoldDict,
    FrozenCaseFoldSet,
    IdentityDict,
    SetProxy,
)


def test_identity_dict_keeps_equal_unhashable_keys_separate() -> None:
    first: list[int] = [1]
    second = first.copy()
    values = IdentityDict(((first, 'first'), (second, 'second')))
    assert list(map(id, values)) == [id(first), id(second)]
    assert values.get(first.copy()) is None
    assert values[first] == 'first'
    assert values.pop(second) == 'second'
    assert values == IdentityDict(((first, 'first'),))
    assert values != IdentityDict(((second, 'first'),))


def test_identity_dict_repr_shows_entries_and_handles_recursion() -> None:
    class NamedDict(IdentityDict[list[int], object]):
        pass

    first, second = [1], [1]
    mapping = NamedDict()
    mapping[first] = 'first'
    mapping[second] = mapping
    assert repr(mapping) == "NamedDict([([1], 'first'), ([1], ...)])"


def test_identity_dict_comparison_is_defined_for_identity_dicts() -> None:
    @dataclass(frozen=True)
    class Key:
        number: int

    first, second = Key(1), Key(1)
    values = IdentityDict(((first, [1]),))
    assert values == IdentityDict(((first, [1]),))
    assert values != IdentityDict(((second, [1]),))
    assert values != IdentityDict(((first, [2]),))
    assert values.__eq__({first: [1]}) is NotImplemented


def test_identity_dict_constructor_accepts_mappings() -> None:
    first, second = [1], [1]
    original = IdentityDict(((first, 'first'), (second, 'second')))
    copied = IdentityDict(original)
    assert copied == original
    assert list(map(id, copied)) == [id(first), id(second)]
    del copied[first]
    assert original[first] == 'first'
    assert copied[second] == 'second'

    key = object()
    values = IdentityDict({key: 'value'})
    assert values[key] == 'value'


def test_identity_dict_update_preserves_distinct_keys_and_subclass_writes() -> None:
    first, second = [1], [1]
    original = IdentityDict(((first, 'new'), (second, 'second')))
    values: IdentityDict[list[int], str] = IdentityDict(((first, 'old'),))
    values.update(original)
    values.update(values)
    assert list(map(id, values)) == [id(first), id(second)]
    assert values[first] == 'new'
    assert values[second] == 'second'

    class UpperValues(IdentityDict[list[int], str]):
        def __setitem__(self, key: list[int], value: str, /) -> None:
            super().__setitem__(key, value.upper())

    assert UpperValues(original)[first] == 'NEW'


def test_identity_dict_update_accepts_keys_protocol_and_keywords() -> None:
    class Source:
        def keys(self) -> tuple[str]:
            return ('key',)

        def __getitem__(self, key: str, /) -> int:
            return len(key)

    values: IdentityDict[str, int] = IdentityDict()
    values.update(Source(), extra=4)
    assert list(values.items()) == [('key', 3), ('extra', 4)]
    values.update(last=5)
    assert list(values.values()) == [3, 4, 5]


@pytest.mark.parametrize('factory', [dict, frozendict])
def test_identity_dict_declines_reflected_union(
    factory: Callable[[dict[object, int]], object],
) -> None:
    a, b = object(), object()
    native = {a: 1}
    left = factory(native)
    values = IdentityDict({b: 2})
    reflected_union = getattr(values, '__ror__')
    assert reflected_union(left) is NotImplemented
    assert reflected_union(IdentityDict(native)) is NotImplemented
    with pytest.raises(TypeError):
        _ = left | values  # pyright: ignore[reportOperatorIssue]
    assert list((values | native).items()) == [(b, 2), (a, 1)]


def test_dict_inplace_union_uses_native_key_equality() -> None:
    @dataclass(frozen=True)
    class Key:
        value: int

    a, b = Key(1), Key(1)
    native = {a: 1}
    alias = native
    native |= IdentityDict({b: 2})
    assert native is alias
    assert list(native.items()) == [(a, 2)]
    assert next(iter(native)) is a


class CaseFoldableKey:
    def __init__(self, value: str) -> None:
        self.value = value

    def casefold(self) -> str:
        return self.value.casefold()


def test_case_fold_dict_accepts_case_foldable_keys() -> None:
    values: CaseFoldDict[str] = CaseFoldDict()
    key = CaseFoldableKey('Straße')

    values[key] = 'value'  # type: ignore[index]

    assert key in values
    assert values[key] == 'value'  # type: ignore[index]
    assert values.get(key) == 'value'  # type: ignore[arg-type]
    assert values.pop(key) == 'value'  # type: ignore[arg-type]


@pytest.mark.parametrize('factory', [CaseFoldSet, FrozenCaseFoldSet])
def test_case_fold_set_contains_case_foldable_objects(
    factory: Callable[[list[str]], CaseFoldSet | FrozenCaseFoldSet],
) -> None:
    values = factory(['Straße'])
    assert CaseFoldableKey('STRASSE') in values
    assert CaseFoldableKey('missing') not in values
    assert object() not in values


def test_case_fold_dict_handles_non_case_foldable_keys_as_mapping_keys() -> None:
    values: CaseFoldDict[str] = CaseFoldDict()
    key = object()

    assert key not in values
    assert values.get(key, 'default') == 'default'  # type: ignore[arg-type]
    assert values.pop(key, 'default') == 'default'  # type: ignore[arg-type]
    with pytest.raises(KeyError):
        values[key]  # type: ignore[index]
    with pytest.raises(KeyError):
        del values[key]  # type: ignore[arg-type]
    with pytest.raises(KeyError):
        values.pop(key)  # type: ignore[arg-type]
    with pytest.raises(TypeError, match='not case-foldable'):
        values[key] = 'value'  # type: ignore[index]


def test_case_fold_dict_pop_distinguishes_missing_default_from_none() -> None:
    values: CaseFoldDict[object] = CaseFoldDict()

    assert values.pop('missing', None) is None
    assert values.pop('missing', default=None) is None
    with pytest.raises(KeyError):
        values.pop('missing')


def test_case_fold_dict_setdefault_uses_storage_for_subclasses() -> None:
    class WithExtraKey(CaseFoldDict[int | None]):
        def __getitem__(self, key: str, /) -> int | None:
            return 2 if key == 'extra' else super().__getitem__(key)

    mapping = WithExtraKey()
    assert mapping.setdefault('extra') is None
    assert mapping.setdefault('EXTRA', 1) is None
    assert mapping.setdefault('Straße', 3) == 3
    assert mapping.setdefault('STRASSE', 4) == 3
    assert dict(mapping.items()) == {'extra': None, 'strasse': 3}


def test_case_fold_dict_copy_and_update_keep_independent_storage() -> None:
    original = CaseFoldDict({'First': 1})
    branch = original.copy()
    branch.update(CaseFoldDict({'SECOND': 2}))
    branch['FIRST'] = 3
    assert dict(original) == {'first': 1}
    assert dict(branch) == {'first': 3, 'second': 2}
    assert branch.pop('SECOND', default=None) == 2
    assert len(branch) == 1
    assert repr(branch) == "CaseFoldDict({'first': 3})"


def test_frozen_case_fold_dict_accepts_case_fold_dict_constructor_inputs() -> None:
    pairs = [('Straße', 1), ('STRASSE', 2)]
    mutable = CaseFoldDict(pairs, EVEREST=3, Strasse=4)
    frozen = FrozenCaseFoldDict(iter(pairs), EVEREST=3, Strasse=4)
    assert list(frozen.items()) == list(mutable.items()) == [('strasse', 4), ('everest', 3)]
    assert FrozenCaseFoldDict(EVEREST=3)['everest'] == 3

    snapshot = FrozenCaseFoldDict(mutable, EVEREST=5)
    mutable['EVEREST'] = 6
    assert snapshot['everest'] == 5


def test_frozen_case_fold_dict_get_and_contains_query_storage() -> None:
    class WithExtraKey(FrozenCaseFoldDict[int]):
        def __getitem__(self, key: str, /) -> int:
            return 2 if key == 'extra' else super().__getitem__(key)

    mapping = WithExtraKey({'a': 1})
    assert mapping['extra'] == 2
    assert mapping.get('extra') is None
    assert 'extra' not in mapping
    assert mapping.get('A') == 1


@pytest.mark.parametrize(
    ('factory', 'storage_type'),
    [(CaseFoldDict, dict), (FrozenCaseFoldDict, frozendict)],
)
def test_case_fold_dict_comparison_passes_storage_to_other_mapping(
    factory: Callable[[dict[str, int]], CaseFoldDict[int] | FrozenCaseFoldDict[int]],
    storage_type: type,
) -> None:
    seen: list[object] = []

    class OtherMapping(UserDict[str, int]):
        def __eq__(self, other: object, /) -> bool:
            seen.append(other)
            return False

    mapping = factory({'Straße': 1})
    assert not mapping == OtherMapping({'strasse': 1})
    assert len(seen) == 1 and type(seen[0]) is storage_type
    assert seen[0] == {'strasse': 1}


def test_frozen_case_fold_dict_supports_non_mutating_dict_operations() -> None:
    mapping = FrozenCaseFoldDict.fromkeys(['Straße', 'Everest'], 1)
    assert mapping.copy() is mapping
    assert hash(mapping) == hash(frozendict.fromkeys(['strasse', 'everest'], 1))
    assert mapping | {'STRASSE': 2} == {'strasse': 2, 'everest': 1}
    assert {'STRASSE': 2, 'CELeste': 3} | mapping == {
        'strasse': 1,
        'celeste': 3,
        'everest': 1,
    }
    alias = mapping
    mapping |= CaseFoldDict(STRASSE=2)
    assert isinstance(mapping, FrozenCaseFoldDict)
    assert mapping is not alias
    assert mapping['Straße'] == 2 and alias['Straße'] == 1
    with pytest.raises(TypeError):
        hash(FrozenCaseFoldDict(a=[]))


def test_frozen_case_fold_set() -> None:
    values = FrozenCaseFoldSet({'Straße', 'Everest'})

    assert 'STRASSE' in values
    assert 'everest' in values
    assert 'Celeste' not in values
    assert len(values) == 2
    assert repr(FrozenCaseFoldSet()) == 'FrozenCaseFoldSet()'
    assert repr(FrozenCaseFoldSet({'Everest'})) == "FrozenCaseFoldSet({'everest'})"
    assert repr(FrozenCaseFoldSet({'frozenset'})) == "FrozenCaseFoldSet({'frozenset'})"
    assert hash(values) == hash(frozenset({'strasse', 'everest'}))
    with pytest.raises(TypeError, match='not case-foldable'):
        FrozenCaseFoldSet([1])  # type: ignore[list-item]


def test_frozen_case_fold_set_named_operations_and_augmented_assignment() -> None:
    members = FrozenCaseFoldSet(['Straße', 'Everest'])
    other = CaseFoldSet(['STRASSE', 'Celeste'])

    for result, expected in (
        (members.union(other, ['SUMMIT']), {'strasse', 'everest', 'celeste', 'summit'}),
        (members.intersection(other, ['STRASSE']), {'strasse'}),
        (members.difference(other, ['MOUNTAIN']), {'everest'}),
        (members.symmetric_difference(other), {'everest', 'celeste'}),
        (members | other, {'strasse', 'everest', 'celeste'}),
    ):
        assert type(result) is FrozenCaseFoldSet
        assert result == expected

    alias = members
    members |= other
    members &= frozenset({'STRASSE', 'Celeste'})
    members -= {'STRASSE'}
    members ^= {'EVEREST'}
    assert type(members) is FrozenCaseFoldSet
    assert members == {'celeste', 'everest'}
    assert alias == {'strasse', 'everest'}


@pytest.mark.parametrize('factory', [CaseFoldSet, FrozenCaseFoldSet])
def test_case_fold_set_comparisons_and_algebra(
    factory: Callable[[list[str]], CaseFoldSet | FrozenCaseFoldSet],
) -> None:
    members = factory(['Straße', 'Everest'])
    assert members == {'strasse', 'everest'}
    assert {'strasse', 'everest'} == members
    assert members != {'STRASSE', 'EVEREST'}
    assert members > {'everest'}
    assert members < {'strasse', 'everest', 'celeste'}
    assert members.isdisjoint([None, 'Celeste'])
    assert not members.isdisjoint(['STRASSE'])
    assert members.issubset(['STRASSE', 'EVEREST', 'Celeste'])
    assert members.issuperset(['STRASSE'])
    with pytest.raises(TypeError):
        operator.or_(members, ['Celeste'])

    results = [
        (members | {'EVEREST', 'Celeste'}, {'strasse', 'everest', 'celeste'}),
        ({'EVEREST', 'Celeste'} | members, {'strasse', 'everest', 'celeste'}),
        (members & {'STRASSE'}, {'strasse'}),
        ({'STRASSE'} & members, {'strasse'}),
        (members - {'STRASSE'}, {'everest'}),
        ({'STRASSE', 'Celeste'} - members, {'celeste'}),
        (members ^ {'STRASSE', 'Celeste'}, {'everest', 'celeste'}),
        ({'STRASSE', 'Celeste'} ^ members, {'everest', 'celeste'}),
    ]
    for result, expected in results:
        assert type(result) is type(members)
        assert result == expected


@pytest.mark.parametrize('factory', [CaseFoldSet, FrozenCaseFoldSet])
def test_case_fold_set_queries_ignore_unfoldable_nonmembers(
    factory: Callable[[list[str]], CaseFoldSet | FrozenCaseFoldSet],
) -> None:
    members = factory(['a'])
    assert members.issubset([1, 'A'])
    assert members.issubset(['A', 1])
    assert not members.issuperset([1])
    assert not members.intersection([1])
    assert not (members & {1})
    assert members - {1} == {'a'}
    with pytest.raises(TypeError, match='not case-foldable'):
        _ = members | {1}


def test_case_fold_set_superset_uses_native_membership_for_set_proxy() -> None:
    class Equivalent:
        def __hash__(self) -> int:
            return hash('strasse')

        def __eq__(self, other: object) -> bool:
            return isinstance(other, str) and other == 'strasse'

    assert CaseFoldSet(['Straße']) >= SetProxy({Equivalent()})


def test_case_fold_set_comparison_passes_native_members_to_other_operand() -> None:
    seen: list[AbstractSet[object]] = []

    class OtherSet(AbstractSet[str]):
        def __contains__(self, value: object, /) -> bool:
            return False

        def __iter__(self) -> Iterator[str]:
            return iter(())

        def __len__(self) -> int:
            return 0

        def __le__(self, other: AbstractSet[object], /) -> bool:
            seen.append(other)
            return False

    assert not CaseFoldSet(['Straße']) >= OtherSet()
    assert len(seen) == 1 and type(seen[0]) is set
    assert seen[0] == {'strasse'}


def test_mutable_case_fold_set_updates_without_rebinding() -> None:
    members = CaseFoldSet(['Straße'])
    alias = members
    members.add('EVEREST')
    members.update(['strasse'], FrozenCaseFoldSet(['Celeste']))
    members |= {'MOUNTAIN'}
    members &= {'STRASSE', 'EVEREST', 'MOUNTAIN'}
    members -= {'Mountain'}
    members ^= {'STRASSE', 'SUMMIT'}
    members.discard('missing')
    assert members is alias
    assert members == {'everest', 'summit'}
    members.remove('EVEREST')
    assert members.copy() == members
    assert members.pop() == 'summit'
    members.clear()
    assert not members


def test_case_fold_set_intersection_waits_to_iterate_later_operands() -> None:
    started: list[str] = []

    def first() -> Iterator[str]:
        started.append('first')
        yield 'A'

    class Broken:
        def __iter__(self) -> Iterator[str]:
            started.append('second')
            raise RuntimeError('broken operand')

    members = CaseFoldSet(['a', 'b'])
    with pytest.raises(RuntimeError, match='broken operand'):
        members.intersection_update(first(), Broken())

    assert started == ['first', 'second']
    assert members == {'a', 'b'}


@pytest.mark.parametrize('factory', [CaseFoldDict, FrozenCaseFoldDict])
def test_case_fold_item_view_folds_membership_but_compares_raw_pairs(
    factory: Callable[[dict[str, str]], CaseFoldDict[str] | FrozenCaseFoldDict[str]],
) -> None:
    items = factory({'Straße': 'value', 'a': 'b'}).items()
    assert ('STRASSE', 'value') in items
    for invalid in (('a',), 'ab', ['a', 'b'], 3):
        assert not operator.contains(items, invalid)
    other = {('STRASSE', 'value')}
    expected = {('strasse', 'value'), ('a', 'b')}
    assert items & other == other & items == set()
    assert items - other == expected
    assert other - items == other
    assert items | other == other | items == expected | other
    assert items ^ other == other ^ items == expected | other
    assert items.isdisjoint(other)
    assert items == FrozenCaseFoldDict({'STRASSE': 'value', 'A': 'b'}).items()
    assert not (CaseFoldDict(a=[1]).items() ^ FrozenCaseFoldDict(A=[1]).items())


@pytest.mark.parametrize('factory', [CaseFoldDict, FrozenCaseFoldDict])
def test_case_fold_key_view_results_keep_folded_membership(
    factory: Callable[[dict[str, int]], CaseFoldDict[int] | FrozenCaseFoldDict[int]],
) -> None:
    keys = factory({'Straße': 1, 'EVEREST': 2}).keys()
    assert keys == {'strasse', 'everest'}
    assert keys != {'STRASSE', 'EVEREST'}
    assert not keys.isdisjoint(['STRASSE'])
    assert not (keys & {1})
    assert keys - {1} == keys

    answers = [
        (keys | {'STRASSE', 'Celeste'}, {'strasse', 'everest', 'celeste'}),
        (keys | ['STRASSE', 'Celeste'], {'strasse', 'everest', 'celeste'}),
        (keys & {'STRASSE'}, {'strasse'}),
        (keys - {'STRASSE'}, {'everest'}),
        ({'STRASSE', 'Celeste'} - keys, {'celeste'}),
        (keys ^ {'STRASSE', 'Celeste'}, {'everest', 'celeste'}),
    ]
    for result, expected in answers:
        assert isinstance(result, CaseFoldSet)
        assert result == expected
        assert all(key.upper() in result for key in expected)
