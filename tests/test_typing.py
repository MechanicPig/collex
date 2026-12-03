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
    items: ItemsView[str, int] = CaseFoldDict({'first': 1}).items()
    assert ('first', 1) in items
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

    sequence = SequenceProxy(sequence=[1, 2])
    assert_type(sequence[0], int)
    assert_type(sequence[:], Sequence[int])
    assert_type(reversed(sequence), Iterator[int])
    assert_type(sequence + ['first'], Sequence[int | str])
    assert_type(['first'] + sequence, Sequence[int | str])
    assert_type(sequence * 2, Sequence[int])
    assert_type(2 * sequence, Sequence[int])
    assert_type(sequence < [2, 3], bool)
    assert_type([1] <= sequence, bool)

    proxy = SetProxy(set={1, 2})
    assert_type(proxy, SetProxy[int])

    class IterableContains:
        def __contains__(self, value: object) -> bool:
            return value == 1

        def __iter__(self) -> Iterator[int]:
            return iter((1,))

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


def test_mapping_factories_and_unions() -> None:
    class NamedOrderedDict(OrderedDict[str, int]):
        pass

    class NamedIdentityDict(IdentityDict[str, int]):
        pass

    class NamedCaseFoldDict(CaseFoldDict[int]):
        pass

    class NamedFrozenCaseFoldDict(FrozenCaseFoldDict[int]):
        pass

    assert_type(NamedOrderedDict(a=1) | {'b': 2}, NamedOrderedDict)
    ordered = OrderedDict({'a': 1})
    assert_type(ordered | {'b': 'value'}, OrderedDict[str, int | str])
    assert_type(ordered.__ror__({'b': 'value'}), OrderedDict[str, int | str])
    frozen = frozendict.fromkeys('b', 'value')
    assert_type(ordered | frozen, OrderedDict[str, int | str])
    assert_type(ordered.__ror__(frozen), OrderedDict[str, int | str])
    assert type({'b': 'value'} | ordered) is OrderedDict
    assert type(frozen | ordered) is frozendict
    assert_type(OrderedDict(a=1).pop(key='a', default='missing'), int | str)
    assert_type(OrderedDict(a=1).setdefault(key='b', default=2), int)
    nullable: OrderedDict[str, int | None] = OrderedDict()
    assert_type(nullable.setdefault(key='a'), int | None)

    assert_type(IdentityDict.fromkeys([1, 2], 'value'), IdentityDict[int, str])
    assert_type(IdentityDict.fromkeys([1, 2]), IdentityDict[int, None])
    assert_type(NamedIdentityDict(a=1) | {'b': 2}, NamedIdentityDict)
    identity: IdentityDict[str, int] = IdentityDict(a=1)
    other: IdentityDict[int, str] = IdentityDict([(2, 'value')])
    assert_type(identity | other, IdentityDict[str | int, int | str])
    assert_type(
        identity.__ror__(other),
        IdentityDict[int | str, str | int],
    )

    assert_type(CaseFoldDict.fromkeys(['A'], 1), CaseFoldDict[int])
    assert_type(CaseFoldDict.fromkeys(['A']), CaseFoldDict[None])
    assert_type(CaseFoldDict[int].fromkeys(['A'], 'value'), CaseFoldDict[str])
    assert_type(FrozenCaseFoldDict.fromkeys(['A'], 1), FrozenCaseFoldDict[int])
    assert_type(FrozenCaseFoldDict.fromkeys(['A'], None), FrozenCaseFoldDict[None])
    assert_type(FrozenCaseFoldDict[int].fromkeys(['A'], 'value'), FrozenCaseFoldDict[str])
    assert_type(CaseFoldDict(a=1) | {'b': 'value'}, CaseFoldDict[int | str])
    assert_type({'b': 'value'} | CaseFoldDict(a=1), CaseFoldDict[int | str])
    assert_type(FrozenCaseFoldDict(a=1) | {'b': 'value'}, FrozenCaseFoldDict[int | str])
    assert_type({'b': 'value'} | FrozenCaseFoldDict(a=1), FrozenCaseFoldDict[int | str])
    assert_type(NamedCaseFoldDict(a=1) | {'b': 2}, NamedCaseFoldDict)
    assert_type({'b': 2} | NamedFrozenCaseFoldDict(a=1), NamedFrozenCaseFoldDict)
    assert_type(CaseFoldDict(a=1).items().mapping['A'], int)
    assert_type(reversed(FrozenCaseFoldDict(a=1).items()), Iterator[tuple[str, int]])
