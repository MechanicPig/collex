from collections.abc import ItemsView, Iterator, Sequence, Set as AbstractSet, ValuesView
from typing import Any, assert_type

from collex import (
    CaseFoldDict,
    CaseFoldSet,
    FrozenCaseFoldDict,
    FrozenCaseFoldSet,
    IdentityDict,
    IdentitySet,
    KeyedDict,
    MappingProxy,
    OrderedDict,
    SequenceProxy,
    SetProxy,
)


def test_type_inference() -> None:
    mapping = OrderedDict({'first': 1})
    from_keywords: OrderedDict[str, int] = OrderedDict(first=1)
    assert_type(from_keywords['first'], int)
    assert_type(mapping['first'], int)
    assert_type(mapping.copy(), OrderedDict[str, int])
    assert_type(reversed(mapping.items()), Iterator[tuple[str, int]])
    assert_type(mapping.keys().mapping['first'], int)
    assert_type(mapping.keys() | {2}, set[str | int])
    assert_type(mapping.items() & {('first', 1)}, set[tuple[str, int]])
    assert_type(MappingProxy(mapping), MappingProxy[str, int])
    assert_type(OrderedDict.fromkeys('ab'), OrderedDict[str, Any | None])
    assert_type(OrderedDict.fromkeys(iterable='ab', value=None), OrderedDict[str, Any | None])
    assert_type(OrderedDict.fromkeys(iterable='ab', value=1), OrderedDict[str, int])

    key: list[int] = []
    entries: list[tuple[list[int], str]] = [(key, 'first')]
    identity = IdentityDict(entries)
    assert_type(identity[key], str)
    assert_type(identity.keys() | [1], IdentitySet[list[int] | int])
    assert_type(identity.keys() & [key], IdentitySet[list[int]])
    assert_type(CaseFoldDict({'first': 1}).items(), ItemsView[str, int])
    assert_type(CaseFoldDict(first=1)['FIRST'], int)
    assert_type(FrozenCaseFoldDict(first=1).get('FIRST', 'missing'), int | str)
    assert_type(CaseFoldDict(first=1).casefolded, MappingProxy[str, int])
    assert_type(FrozenCaseFoldDict(first=1).casefolded, frozendict[str, int])
    assert_type(CaseFoldSet(['first']).casefolded, SetProxy[str])
    assert_type(FrozenCaseFoldSet(['first']).casefolded, frozenset[str])
    assert_type(FrozenCaseFoldDict({'first': 1}).keys() | {'FIRST'}, CaseFoldSet)
    nullable: CaseFoldDict[int | None] = CaseFoldDict()
    assert_type(nullable.setdefault('missing'), int | None)
    assert_type(CaseFoldDict(a=1).setdefault('missing', 2), int)
    assert_type(CaseFoldSet(['first']) | {'FIRST'}, CaseFoldSet)
    assert_type(FrozenCaseFoldSet(['first']).intersection(['FIRST']), FrozenCaseFoldSet)

    class TaggedSet(CaseFoldSet):
        pass

    class TaggedFrozenSet(FrozenCaseFoldSet):
        pass

    assert_type(TaggedSet(['first']) | {'FIRST'}, TaggedSet)
    assert_type(TaggedFrozenSet(['first']).intersection(['FIRST']), TaggedFrozenSet)
    assert_type(KeyedDict([1], key=str).values(), ValuesView[int])
    assert_type(KeyedDict([1], key=str).mapping, MappingProxy[str, int])

    sequence = SequenceProxy([1, 2])
    assert_type(sequence[0], int)
    assert_type(sequence[:], Sequence[int])
    assert_type(reversed(sequence), Iterator[int])
    assert_type(sequence + ['first'], Sequence[int | str])
    assert_type(['first'] + sequence, Sequence[int | str])
    assert_type(sequence * 2, Sequence[int])
    assert_type(2 * sequence, Sequence[int])
    assert_type(sequence < [2, 3], bool)
    assert_type([1] <= sequence, bool)

    proxy = SetProxy({1, 2})
    assert_type(SetProxy(range(3)), SetProxy[int])
    assert_type(SetProxy({'first': 1}), SetProxy[str])

    class Contains:
        def __contains__(self, value: object) -> bool:
            return value == 1

    class IterableContains(Contains):
        def __iter__(self) -> Iterator[int]:
            return iter((1,))

    assert_type(SetProxy(Contains()), SetProxy[object])
    assert_type(SetProxy(IterableContains()), SetProxy[int])
    assert_type(proxy & {1, 3}, AbstractSet[int])
    assert_type(proxy | {'first'}, AbstractSet[int | str])
    assert_type({'first'} | proxy, set[str | int])

    def accepts_abstract_set(values: AbstractSet[int]) -> bool:
        return values.isdisjoint([3])

    assert accepts_abstract_set(proxy)

    members = IdentitySet([key])
    assert_type(members.pop(), list[int])
    assert_type(members | {1}, IdentitySet[list[int] | int])
    assert_type(members.intersection([key]), IdentitySet[list[int]])
    assert_type(iter(members), Iterator[list[int]])
