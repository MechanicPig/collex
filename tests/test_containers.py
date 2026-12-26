import operator
import sys
from collections import UserDict
from collections.abc import (
    Callable,
    ItemsView,
    Iterable,
    Iterator,
    KeysView,
    Mapping,
    MutableMapping,
    Reversible,
    Set as AbstractSet,
    ValuesView,
)
from copy import copy
from dataclasses import dataclass
from inspect import isabstract
from types import NotImplementedType

import pytest

import collex
from collex import (
    CaseFoldDict,
    CaseFoldMapping,
    CaseFoldSet,
    FrozenCaseFoldSet,
    IdentityDict,
    MappingProxy,
    SetProxy,
)

if sys.version_info >= (3, 15):
    from builtins import frozendict

    from collex import FrozenCaseFoldDict

    NATIVE_DICTS = (dict, frozendict)
    CASE_FOLD_DICTS = (CaseFoldDict, FrozenCaseFoldDict)
    type _FoldedDict[VT] = CaseFoldDict[VT] | FrozenCaseFoldDict[VT]
else:
    NATIVE_DICTS = (dict,)
    CASE_FOLD_DICTS = (CaseFoldDict,)
    type _FoldedDict[VT] = CaseFoldDict[VT]


def test_frozen_case_fold_dict_availability() -> None:
    for module in (collex, collex.casefold):
        assert hasattr(module, 'FrozenCaseFoldDict') == (sys.version_info >= (3, 15))
    if sys.version_info >= (3, 15):
        assert collex.FrozenCaseFoldDict is collex.casefold.FrozenCaseFoldDict


def test_identity_dict_keeps_equal_unhashable_keys_separate() -> None:
    first: list[int] = [1]
    second = first.copy()
    values = IdentityDict(((first, 'first'), (second, 'second')))
    assert issubclass(IdentityDict, MutableMapping)
    assert isinstance(values, MutableMapping)
    assert isinstance(values.keys(), KeysView)
    assert isinstance(values.items(), ItemsView)
    assert isinstance(values.values(), ValuesView)
    assert list(map(id, values)) == [id(first), id(second)]
    assert values.get(first.copy()) is None
    assert values[first] == 'first'
    assert values.pop(second) == 'second'
    assert values == IdentityDict(((first, 'first'),))
    assert values != IdentityDict(((second, 'first'),))


def test_identity_dict_repr_shows_entries_and_handles_recursion() -> None:
    original = IdentityDict([([1], 'first'), ([1], 'second')])
    rebuilt = eval(repr(original), {'__builtins__': {}, 'IdentityDict': IdentityDict})
    assert type(rebuilt) is IdentityDict
    assert list(rebuilt.items()) == [([1], 'first'), ([1], 'second')]
    assert repr(IdentityDict()) == 'IdentityDict()'

    class NamedDict(IdentityDict[list[int], object]):
        pass

    first, second = [1], [1]
    mapping = NamedDict()
    mapping[first] = 'first'
    mapping[second] = mapping
    assert repr(mapping) == "NamedDict([([1], 'first'), ([1], NamedDict(...))])"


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
    subclass = UpperValues([(first, 'new')])
    subclass.update([(second, 'second')])
    assert list(subclass.values()) == ['NEW', 'SECOND']


def test_identity_dict_rebuilds_index_after_deletions() -> None:
    keys = [[1] for _ in range(128)]
    values = IdentityDict((key, i) for i, key in enumerate(keys[:64]))
    for key in keys[:64:2]:
        del values[key]
    surviving = keys[1:64:2]
    assert list(map(id, values.copy())) == list(map(id, surviving))

    values.update((key, i) for i, key in enumerate(keys[64:], 64))
    assert list(map(id, values)) == list(map(id, surviving + keys[64:]))
    assert list(values.values()) == [*range(1, 64, 2), *range(64, 128)]
    assert values.setdefault(keys[1], -1) == 1
    assert values.pop(keys[0], -1) == -1
    key, value = values.popitem()
    assert key is keys[-1] and value == 127


def test_identity_dict_merge_list_reads_changes_from_value_finalizers() -> None:
    # The exact-list merge must remain safe when a finalizer changes its input.
    first, second, third = object(), object(), object()
    pairs: list[tuple[object, object]] = [(first, 1), (second, 2)]

    class Replaced:
        def __del__(self) -> None:
            pairs[1:] = [(third, 3)]

    mapping: IdentityDict[object, object] = IdentityDict([(first, Replaced())])
    mapping.update(pairs)
    assert list(mapping.items()) == [(first, 1), (third, 3)]

    pair_tuple = tuple(pairs)
    assert list(IdentityDict(pair_tuple).items()) == pairs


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


@pytest.mark.parametrize('factory', NATIVE_DICTS)
def test_identity_dict_declines_reflected_union(
    factory: Callable[[dict[object, int]], object],
) -> None:
    a, b = object(), object()
    native = {a: 1}
    left = factory(native)
    values = IdentityDict({b: 2})
    reflected_union = getattr(values, '__ror__')
    assert reflected_union(left) is NotImplemented
    with pytest.raises(TypeError):
        _ = left | values  # pyright: ignore[reportOperatorIssue]
    assert list((values | native).items()) == [(b, 2), (a, 1)]


def test_identity_dict_reflected_union_applies_right_values_last() -> None:
    first, second = [1], [1]
    left: IdentityDict[list[int], str] = IdentityDict([(first, 'old'), (second, 'also left')])
    right: IdentityDict[list[int], str] = IdentityDict([(first, 'new')])
    result = right.__ror__(left)
    assert type(result) is IdentityDict
    assert list(map(id, result)) == [id(first), id(second)]
    assert list(result.values()) == ['new', 'also left']


def test_identity_dict_reflected_dispatch_for_subclasses() -> None:
    class Inherited(IdentityDict[str, int]):
        pass

    class Forward(IdentityDict[str, int]):
        def __or__(self, other: object, /) -> NotImplementedType:  # pyright: ignore[reportIncompatibleMethodOverride]
            return NotImplemented

    class Reflected(IdentityDict[str, int]):
        def __ror__[KT, VT](
            self, other: IdentityDict[KT, VT], /
        ) -> IdentityDict[KT | str, VT | int]:
            return IdentityDict([('reflected', 1)])

    left, right = Forward(a=1, b=2), Inherited(a=3)
    result = operator.or_(left, right)
    assert type(result) is Forward
    assert list(result.items()) == [('a', 3), ('b', 2)]
    assert left.__or__(right) is NotImplemented
    assert (IdentityDict(a=1) | Reflected(a=2)) == IdentityDict(reflected=1)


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


def test_case_fold_mapping_is_the_common_read_only_interface() -> None:
    assert isabstract(CaseFoldMapping)
    assert issubclass(CaseFoldMapping, Mapping)
    assert not issubclass(CaseFoldMapping, MutableMapping)
    assert not issubclass(CaseFoldMapping, Reversible)
    for factory in CASE_FOLD_DICTS:
        assert isinstance(factory(), CaseFoldMapping)
    assert not isinstance({}, CaseFoldMapping)
    assert not isinstance(CaseFoldSet(), CaseFoldMapping)


@pytest.mark.parametrize('factory', [dict, UserDict])
def test_case_fold_mapping_subclass_only_needs_casefolded(
    factory: Callable[[dict[str, int]], MutableMapping[str, int]],
) -> None:
    source = factory({'strasse': 1})

    class Labels(CaseFoldMapping[int]):
        __slots__ = ()

        @property
        def casefolded(self) -> Mapping[str, int]:
            return MappingProxy(source)

    labels = Labels()
    assert labels['Straße'] == labels.get('STRASSE') == 1
    assert labels.get('missing', 0) == 0
    assert 'Straße' not in labels.casefolded
    assert CaseFoldableKey('Straße') in labels
    assert object() not in labels
    with pytest.raises(KeyError):
        labels['missing']

    keys, items, values = labels.keys(), labels.items(), labels.values()
    source['café'] = 2
    assert len(labels) == 2
    assert list(labels) == list(keys) == ['strasse', 'café']
    assert list(items) == [('strasse', 1), ('café', 2)]
    assert list(values) == [1, 2]
    for obj in (labels, keys, items, values):
        assert not isinstance(obj, Reversible)
        with pytest.raises(TypeError):
            reversed(obj)  # pyright: ignore[reportCallIssue, reportArgumentType]
    for view in (keys, items, values):
        assert view.mapping['CAFÉ'] == 2
        assert not hasattr(view.mapping, '__setitem__')
        with pytest.raises(TypeError):
            reversed(view.mapping)  # pyright: ignore[reportCallIssue, reportArgumentType]
    assert 'CAFÉ' in keys and ('Straße', 1) in items
    assert keys & {'Straße'} == CaseFoldSet(['STRASSE'])

    mutable = CaseFoldDict(labels)
    copies = [cls(labels) for cls in CASE_FOLD_DICTS]
    for snapshot in copies:
        assert mutable == labels == snapshot == mutable
    assert labels == {'strasse': 1, 'café': 2}
    assert labels != {'STRASSE': 1, 'café': 2}
    source['strasse'] = 3
    mutable.update(labels, CAFÉ=4)
    assert mutable.casefolded == {'strasse': 3, 'café': 4}
    for snapshot in copies:
        assert snapshot['Straße'] == 1


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_dict_and_views_are_reversible(
    factory: type[_FoldedDict[int]],
) -> None:
    mapping = factory({'Straße': 1, 'CAFÉ': 2})
    assert list(reversed(mapping)) == ['café', 'strasse']
    assert list(reversed(mapping.keys())) == ['café', 'strasse']
    assert list(reversed(mapping.items())) == [('café', 2), ('strasse', 1)]
    assert list(reversed(mapping.values())) == [2, 1]
    for view in (mapping.keys(), mapping.items(), mapping.values()):
        assert list(reversed(view.mapping)) == ['café', 'strasse']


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


def test_copy_case_fold_dict_preserves_subclass_state_and_owns_membership() -> None:
    class TaggedDict(CaseFoldDict[list[int]]):
        __slots__ = ('slot', '__private')

        def __init__(self, value: list[int]) -> None:
            super().__init__(STRASSE=value)
            self.label = value
            self.slot = value
            self.__private = value

        def private_value(self) -> list[int]:
            return self.__private

    value: list[int] = []
    mapping = TaggedDict(value)
    original_view = mapping.casefolded
    cloned = copy(mapping)
    cloned_view = cloned.casefolded
    cloned['EVEREST'] = []
    mapping['CELESTE'] = []
    value.append(1)
    assert type(cloned) is TaggedDict
    assert cloned.label is cloned.slot is cloned.private_value() is value
    assert cloned['Straße'] is mapping['STRASSE'] is value
    assert list(original_view) == ['strasse', 'celeste']
    assert list(cloned_view) == ['strasse', 'everest']

    plain = CaseFoldDict(STRASSE=value)
    copy(plain).clear()
    assert plain['Straße'] is value


def test_copy_case_fold_set_preserves_subclass_state_and_owns_membership() -> None:
    class TaggedSet(CaseFoldSet):
        __slots__ = ('slot',)
        label: list[int]
        slot: list[int]

    members = TaggedSet(['Straße'])
    state: list[int] = []
    members.label = members.slot = state
    original_view = members.casefolded
    cloned = copy(members)
    cloned_view = cloned.casefolded
    cloned.add('EVEREST')
    members.add('CELESTE')
    assert type(cloned) is TaggedSet
    assert cloned.label is cloned.slot is state
    assert set(original_view) == {'strasse', 'celeste'}
    assert set(cloned_view) == {'strasse', 'everest'}

    plain = CaseFoldSet(['Straße'])
    copy(plain).clear()
    assert 'STRASSE' in plain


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


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_dict_accepts_constructor_parameter_names_as_keys(
    factory: type[_FoldedDict[int]],
) -> None:
    mapping = factory(cls=1, self=2, other=3)
    assert mapping.casefolded == {'cls': 1, 'self': 2, 'other': 3}


def test_case_fold_dict_initialization_updates_existing_storage() -> None:
    def broken() -> Iterator[tuple[str, int]]:
        yield 'NEW', 3
        raise RuntimeError('broken iterator')

    mapping: CaseFoldDict[int] = CaseFoldDict.__new__(CaseFoldDict, ignored=0)
    assert not mapping
    view = mapping.casefolded
    mapping.__init__(KEEP=1, CHANGE=1)
    mapping.__init__(change=2)
    mapping.__init__()
    with pytest.raises(RuntimeError, match='broken iterator'):
        mapping.__init__(broken())

    assert mapping.casefolded == view == {'keep': 1, 'change': 2, 'new': 3}


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_dict_compares_native_storage_and_defers_to_custom_mappings(
    factory: Callable[[dict[str, int]], CaseFoldMapping[int]],
) -> None:
    class NativeDict(dict[str, int]):
        pass

    class LookupDict(UserDict[str, int]):
        def __eq__(self, other: object, /) -> bool:
            if not isinstance(other, Mapping):
                return NotImplemented
            return len(other) == 1 and other.get('STRASSE') == 1

    mapping = factory({'Straße': 1})
    for cls in CASE_FOLD_DICTS:
        assert mapping == cls(STRASSE=1) == mapping
    for native in (*NATIVE_DICTS, NativeDict):
        other = native.fromkeys(['strasse'], 1)
        assert mapping.__eq__(other) is True
        assert mapping == other and other == mapping
    assert mapping != {'STRASSE': 1} and {'STRASSE': 1} != mapping
    for other in (UserDict(strasse=1), LookupDict(STRASSE=1)):
        assert mapping.__eq__(other) is NotImplemented
        assert mapping == other and other == mapping
    upper = UserDict(STRASSE=1)
    assert mapping != upper and upper != mapping
    assert mapping != IdentityDict([(['strasse'], 1)])


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_mapping_preserves_value_comparison_order(
    factory: Callable[[dict[str, object]], CaseFoldMapping[object]],
) -> None:
    class Value:
        def __init__(self, result: bool) -> None:
            self.result = result

        def __eq__(self, other: object, /) -> bool:
            return self.result

    class Custom(CaseFoldMapping[Value]):
        @property
        def casefolded(self) -> Mapping[str, Value]:
            return MappingProxy({'a': Value(False)})

    left = factory({'A': Value(True)})
    for right in (CaseFoldDict(a=Value(False)), Custom()):
        assert left == right
        assert right != left


def test_case_folded_exposes_normalized_read_only_storage() -> None:
    mapping = CaseFoldDict(STRASSE=1)
    members = CaseFoldSet(['Straße'])
    keys, strings = mapping.casefolded, members.casefolded
    assert isinstance(keys, MappingProxy)
    assert isinstance(strings, SetProxy)
    assert 'STRASSE' not in keys and 'STRASSE' not in strings
    assert not hasattr(keys, '__setitem__') and not hasattr(strings, 'add')

    frozen_set = FrozenCaseFoldSet(members)
    if sys.version_info >= (3, 15):
        frozen_mapping = FrozenCaseFoldDict(mapping)
        assert type(frozen_mapping.casefolded) is frozendict
    assert type(frozen_set.casefolded) is frozenset

    mapping['EVEREST'] = 2
    members.add('Everest')
    assert keys == {'strasse': 1, 'everest': 2}
    assert strings == {'strasse', 'everest'}
    if sys.version_info >= (3, 15):
        assert frozen_mapping.casefolded == {'strasse': 1}
    assert frozen_set.casefolded == {'strasse'}


if sys.version_info >= (3, 15):

    def test_frozen_case_fold_dict_accepts_case_fold_dict_constructor_inputs() -> None:
        pairs = [('Straße', 1), ('STRASSE', 2)]
        mutable = CaseFoldDict(pairs, EVEREST=3, Strasse=4)
        frozen = FrozenCaseFoldDict(iter(pairs), EVEREST=3, Strasse=4)
        assert list(frozen.items()) == list(mutable.items()) == [('strasse', 4), ('everest', 3)]
        assert FrozenCaseFoldDict(EVEREST=3)['everest'] == 3

        snapshot = FrozenCaseFoldDict(mutable)
        overridden = FrozenCaseFoldDict(mutable, EVEREST=5)
        mutable['EVEREST'] = 6
        assert snapshot['everest'] == 3
        assert overridden['everest'] == 5

    def test_frozen_case_fold_dict_reuses_exact_instances_without_keywords() -> None:
        empty: FrozenCaseFoldDict[int] = FrozenCaseFoldDict()
        original = FrozenCaseFoldDict({'Straße': 1})
        assert FrozenCaseFoldDict(empty) is empty
        assert FrozenCaseFoldDict(original) is original
        assert FrozenCaseFoldDict(original, STRASSE=1) is not original

        updated = FrozenCaseFoldDict(original, STRASSE=2)
        assert updated is not original
        assert updated.casefolded == {'strasse': 2}
        assert original['Straße'] == 1

    def test_frozen_case_fold_dict_constructs_fresh_instances_for_subclasses() -> None:
        class Derived(FrozenCaseFoldDict[int]):
            def __init__(self, other: FrozenCaseFoldDict[int], /) -> None:
                self.source = other

        original = FrozenCaseFoldDict(A=1)
        derived = Derived(original)
        another = Derived(derived)
        plain = FrozenCaseFoldDict(derived)
        assert type(derived) is type(another) is Derived
        assert another is not derived
        assert another.source is derived
        assert derived.source is original
        assert type(plain) is FrozenCaseFoldDict
        assert plain == another == derived == original

    def test_frozen_case_fold_dict_get_and_contains_query_storage() -> None:
        class WithExtraKey(FrozenCaseFoldDict[int]):
            def __getitem__(self, key: str, /) -> int:
                return 2 if key == 'extra' else super().__getitem__(key)

        mapping = WithExtraKey({'a': 1})
        assert mapping['extra'] == 2
        assert mapping.get('extra') is None
        assert 'extra' not in mapping
        assert mapping.get('A') == 1

    def test_frozen_case_fold_dict_and_frozendict_share_equality_and_hash() -> None:
        folded = FrozenCaseFoldDict(STRASSE=1)
        native = frozendict.fromkeys(['strasse'], 1)
        assert folded == native and native == folded
        assert hash(folded) == hash(native)
        keys: dict[object, str] = {native: 'value'}
        assert keys[folded] == 'value'

    def test_frozen_case_fold_dict_supports_non_mutating_dict_operations() -> None:
        mapping = FrozenCaseFoldDict.fromkeys(['Straße', 'Everest'], 1)
        assert mapping.copy() is mapping
        assert hash(mapping) == hash(frozendict.fromkeys(['strasse', 'everest'], 1))
        assert (mapping | {'STRASSE': 2}).casefolded == {'strasse': 2, 'everest': 1}
        assert ({'STRASSE': 2, 'CELeste': 3} | mapping).casefolded == {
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
        assert result.casefolded == expected

    alias = members
    members |= other
    members &= frozenset({'STRASSE', 'Celeste'})
    members -= {'STRASSE'}
    members ^= {'EVEREST'}
    assert type(members) is FrozenCaseFoldSet
    assert members.casefolded == {'celeste', 'everest'}
    assert alias.casefolded == {'strasse', 'everest'}


@pytest.mark.parametrize('factory', [CaseFoldSet, FrozenCaseFoldSet])
def test_case_fold_set_comparisons_and_algebra(
    factory: Callable[[list[str]], CaseFoldSet | FrozenCaseFoldSet],
) -> None:
    members = factory(['Straße', 'Everest'])
    assert members == CaseFoldSet(['STRASSE', 'EVEREST']) == FrozenCaseFoldSet(members)
    assert members > FrozenCaseFoldSet(['EVEREST'])
    assert members < CaseFoldSet(['STRASSE', 'EVEREST', 'CELESTE'])

    class NativeSet(set[str]):
        pass

    for native in (
        {'strasse', 'everest'},
        frozenset({'strasse', 'everest'}),
        NativeSet({'strasse', 'everest'}),
    ):
        assert members.__eq__(native) is True
        assert members == native and native == members
        assert members <= native and native <= members
        assert members >= native and native >= members
        assert not (members < native or native < members)
        assert not (members > native or native > members)
        assert members.casefolded == native
    assert members > {'everest'} and {'everest'} < members
    assert members < frozenset({'strasse', 'everest', 'celeste'})
    assert members != {'STRASSE', 'everest'} and {'STRASSE', 'everest'} != members
    assert not members >= {'STRASSE'}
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
        assert result.casefolded == expected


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
    assert (members - {1}).casefolded == {'a'}
    with pytest.raises(TypeError, match='not case-foldable'):
        _ = members | {1}  # pyright: ignore[reportOperatorIssue]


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
    assert members.casefolded == {'everest', 'summit'}
    members.remove('EVEREST')
    assert members.copy() == members
    assert members.pop() == 'summit'
    members.clear()
    assert not members


def test_case_fold_set_initialization_calls_subclass_methods() -> None:
    calls: list[str] = []

    class TracedSet(CaseFoldSet):
        def clear(self) -> None:
            calls.append('clear')
            super().clear()

        def update(self, *others: Iterable[str]) -> None:
            calls.append('update')
            super().update(*others)

    members = TracedSet(['Straße'])
    assert calls == ['clear', 'update']  # The current initialization calls these hooks in order.
    assert members.casefolded == {'strasse'}


@pytest.mark.parametrize('values', [(), ('NEW',)])
@pytest.mark.parametrize('initialized', [False, True])
def test_case_fold_set_initialization_keeps_partial_results(
    values: tuple[str, ...], initialized: bool
) -> None:
    def broken() -> Iterator[str]:
        yield from values
        raise RuntimeError('broken iterator')

    if initialized:
        members = CaseFoldSet(['old'])
    else:
        members = CaseFoldSet.__new__(CaseFoldSet, ['ignored'])
        assert len(members) == 0
        assert repr(members) == 'CaseFoldSet()'
    view = members.casefolded
    with pytest.raises(RuntimeError, match='broken iterator'):
        members.__init__(broken())

    expected = {value.casefold() for value in values}
    assert members.casefolded == view == expected
    members.__init__(['RESET'])
    assert members.casefolded == view == {'reset'}


@pytest.mark.parametrize(
    ('operation', 'expected'),
    [
        ('update', {'a', 'b', 'c'}),
        ('intersection_update', {'a', 'b'}),
        ('difference_update', {'b'}),
    ],
)
def test_case_fold_set_updates_iterate_operands_in_order(
    operation: str, expected: set[str]
) -> None:
    started: list[str] = []

    def first() -> Iterator[str]:
        started.append('first')
        yield 'A'
        yield 'C'

    class Broken:
        def __iter__(self) -> Iterator[str]:
            started.append('second')
            raise RuntimeError('broken operand')

    members = CaseFoldSet(['a', 'b'])
    with pytest.raises(RuntimeError, match='broken operand'):
        getattr(members, operation)(first(), Broken())

    assert started == ['first', 'second']
    assert members.casefolded == expected


class _DerivedItemsDict(UserDict[str, str]):
    class Items(ItemsView[str, str]):
        pass

    def items(self) -> ItemsView[str, str]:
        return self.Items(self)


@pytest.mark.parametrize('factory', [UserDict, _DerivedItemsDict])
def test_case_fold_mapping_items_require_pairs_for_set_operations(
    factory: Callable[[dict[str, str]], UserDict[str, str]],
) -> None:
    source = factory({'a': 'b'})

    class Labels(CaseFoldMapping[str]):
        @property
        def casefolded(self) -> Mapping[str, str]:
            return MappingProxy(source)

    items = Labels().items()
    assert 'ab' not in items
    assert items & {'ab'} == {'ab'} & items == set()
    assert items.isdisjoint(['ab', ['a', 'b'], 1, ('a',)])
    assert items & [1, ('a',), ['a', 'b'], ('A', 'b')] == set()
    assert not items >= {'ab'}
    assert {'ab'} - items == {'ab'}
    assert items ^ {'ab'} == {('a', 'b'), 'ab'}
    assert ('A', 'b') in items
    source['a'] = 'c'
    assert items & {('a', 'b'), ('a', 'c')} == {('a', 'c')}


def test_case_fold_mapping_items_xor_uses_stored_keys_and_members() -> None:
    source = UserDict(strasse='value')

    class Labels(CaseFoldMapping[str]):
        @property
        def casefolded(self) -> Mapping[str, str]:
            return MappingProxy(source)

    labels = Labels()
    items = labels.items()
    expected = {('strasse', 'value'), 'strasse'}
    for other in (labels.keys(), CaseFoldSet(['Straße']), FrozenCaseFoldSet(['Straße'])):
        assert items.isdisjoint(other)
        assert items & other == set()
        assert items - other == {('strasse', 'value')}
        assert items | other == expected
        assert items ^ other == expected
        assert items.__rxor__(other) == expected


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_item_view_folds_membership_but_compares_raw_pairs(
    factory: Callable[[dict[str, str]], CaseFoldMapping[str]],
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
    for cls in CASE_FOLD_DICTS:
        assert items == cls({'STRASSE': 'value', 'A': 'b'}).items()
        assert not (CaseFoldDict(a=[1]).items() ^ cls(A=[1]).items())


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_key_view_results_keep_folded_membership(
    factory: Callable[[dict[str, int]], CaseFoldMapping[int]],
) -> None:
    keys = factory({'Straße': 1, 'EVEREST': 2}).keys()
    assert keys == CaseFoldSet(['STRASSE', 'Everest'])
    assert keys == {'strasse', 'everest'}
    assert not keys.isdisjoint(['STRASSE'])
    assert not (keys & {1})
    assert keys - {1} == keys

    answers = [
        (keys | {'STRASSE', 'Celeste'}, {'strasse', 'everest', 'celeste'}),
        (keys | ['STRASSE', 'Celeste'], {'strasse', 'everest', 'celeste'}),
        (['Straße', 'Celeste'] | keys, {'strasse', 'everest', 'celeste'}),
        (keys & {'STRASSE'}, {'strasse'}),
        (['Straße'] & keys, {'strasse'}),
        (keys - {'STRASSE'}, {'everest'}),
        ({'STRASSE', 'Celeste'} - keys, {'celeste'}),
        (keys ^ {'STRASSE', 'Celeste'}, {'everest', 'celeste'}),
        (['Straße', 'Celeste'] ^ keys, {'everest', 'celeste'}),
    ]
    for result, expected in answers:
        assert isinstance(result, CaseFoldSet)
        assert result.casefolded == expected
        assert all(key.upper() in result for key in expected)


@pytest.mark.parametrize('factory', [CaseFoldSet, FrozenCaseFoldSet])
def test_case_fold_set_defers_comparison_to_custom_sets(
    factory: Callable[[list[str]], CaseFoldSet | FrozenCaseFoldSet],
) -> None:
    class PlainSet(AbstractSet[str]):
        def __len__(self) -> int:
            return 1

        def __iter__(self) -> Iterator[str]:
            return iter(('STRASSE',))

        def __contains__(self, other: object, /) -> bool:
            return other == 'STRASSE'

    folded = factory(['Straße'])
    plain = PlainSet()
    assert folded.__eq__(plain) is NotImplemented
    assert folded.__ge__(plain) is NotImplemented
    assert folded.__le__(plain) is NotImplemented
    assert folded == plain and plain == folded
    assert folded >= plain and plain <= folded
    assert not (folded <= plain or plain >= folded)


def test_frozen_case_fold_set_and_frozenset_share_equality_and_hash() -> None:
    folded = FrozenCaseFoldSet(['Straße'])
    native = frozenset({'strasse'})
    assert folded == native and native == folded
    assert hash(folded) == hash(native)
    keys: dict[object, str] = {native: 'value'}
    assert keys[folded] == 'value'


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_keys_compare_with_native_sets_and_keys_views(
    factory: Callable[[dict[str, int]], CaseFoldMapping[int]],
) -> None:
    keys = factory({'STRASSE': 1}).keys()
    for cls in CASE_FOLD_DICTS:
        larger = cls(Strasse=1, Everest=2).keys()
        assert keys < larger and larger > keys
    for native in (
        {'strasse'},
        frozenset({'strasse'}),
        *(cls.fromkeys(['strasse'], 1).keys() for cls in NATIVE_DICTS),
    ):
        assert keys == native and native == keys
        assert keys <= native and native >= keys
        assert keys >= native and native <= keys
    assert keys < {'strasse': 1, 'everest': 2}.keys()
    assert {'strasse': 1, 'everest': 2}.keys() > keys
    assert keys != {'STRASSE': 1}.keys() and {'STRASSE': 1}.keys() != keys
    assert keys != {'STRASSE'}
    assert CaseFoldSet(['Straße']) == {'strasse': 1}.keys()
    assert {'strasse': 1}.keys() <= FrozenCaseFoldSet(['Straße', 'Everest'])

    custom = UserDict(STRASSE=1).keys()
    assert keys.__eq__(custom) is NotImplemented
    assert keys == custom and custom == keys


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_items_compare_with_native_views_and_sets(
    factory: Callable[[dict[str, int]], CaseFoldMapping[int]],
) -> None:
    items = factory({'STRASSE': 1}).items()
    pair = ('strasse', 1)
    for other in (
        {pair},
        frozenset({pair}),
        {pair: None}.keys(),
        *(cls.fromkeys(['strasse'], 1).items() for cls in NATIVE_DICTS),
    ):
        assert items == other and other == items
        assert not (items != other or other != items)
        assert items <= other and other >= items
        assert items >= other and other <= items
    for cls in CASE_FOLD_DICTS:
        larger = cls(Strasse=1, Everest=2).items()
        assert items < larger and larger > items
    assert items < {pair, ('everest', 2)} and {pair, ('everest', 2)} > items
    assert items != {('STRASSE', 1)} and {('STRASSE', 1)} != items
    assert items != {'STRASSE': 1}.items()


@pytest.mark.parametrize('factory', CASE_FOLD_DICTS)
def test_case_fold_items_comparison_preserves_unhashable_values(
    factory: Callable[[dict[str, list[int]]], CaseFoldMapping[list[int]]],
) -> None:
    items = factory({'STRASSE': [1]}).items()
    other = {'strasse': [1]}.items()
    larger = {'strasse': [1], 'everest': [2]}.items()
    assert items == other and other == items
    assert items != {'strasse': [2]}.items()
    assert items < larger and larger > items
    for cls in CASE_FOLD_DICTS:
        assert items <= cls(STRASSE=[1]).items()


def test_case_fold_items_leave_custom_comparison_to_the_other_operand() -> None:
    items = CaseFoldDict(STRASSE=1).items()
    calls: list[tuple[str, object]] = []

    class Reflected(AbstractSet[object]):
        def __contains__(self, value: object, /) -> bool:
            return False

        def __len__(self) -> int:
            return 0

        def __iter__(self) -> Iterator[object]:
            return iter(())

        def __eq__(self, other: object, /) -> bool:
            calls.append(('eq', other))
            return other is items

        def __ge__(self, other: AbstractSet[object], /) -> bool:
            calls.append(('ge', other))
            return other is items

    custom = Reflected()
    for method in (
        items.__eq__,
        items.__ne__,
        items.__lt__,
        items.__le__,
        items.__gt__,
        items.__ge__,
    ):
        assert method(custom) is NotImplemented
    assert calls == []
    assert items == custom and items <= custom
    assert [operation for operation, _ in calls] == ['eq', 'ge']
    assert all(other is items for _, other in calls)
