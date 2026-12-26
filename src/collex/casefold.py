import sys
from abc import abstractmethod
from collections.abc import (
    Container,
    ItemsView,
    Iterable,
    Iterator,
    KeysView,
    Mapping,
    MutableMapping,
    MutableSet,
    Reversible,
    Set as AbstractSet,
    ValuesView,
)
from itertools import repeat
from reprlib import recursive_repr
from typing import TYPE_CHECKING, Any, Protocol, Self, TypeVar, cast, overload

from ._compat import _MISSING, DICT_TYPES, AnyDict, Missing
from .proxy import MappingProxy, SetProxy

if sys.version_info >= (3, 15):
    from builtins import frozendict

if TYPE_CHECKING:
    from _typeshed import SupportsKeysAndGetItem
else:
    from collections.abc import Mapping as SupportsKeysAndGetItem

_DICT_KEYS_TYPE = type({}.keys())

type _Item[VT] = tuple[str, VT]
type _UpdateSource[VT] = SupportsKeysAndGetItem[str, VT] | Iterable[_Item[VT]]
type _SetStorage = set[str] | frozenset[str] | KeysView[str]


def _copy_with_storage[T](source: T, storage: object, /) -> T:
    # Use the default instance state so subclasses keep their attributes and slots.
    result = object.__new__(type(source))
    state = cast(
        dict[str, object] | tuple[dict[str, object] | None, dict[str, object]] | None,
        object.__getstate__(source),
    )
    if isinstance(state, tuple):
        attributes, slots = state
    else:
        attributes, slots = state, None
    if attributes is not None:
        result.__dict__.update(attributes)
    if slots is not None:
        for name, value in slots.items():
            object.__setattr__(result, name, value)
    object.__setattr__(result, '_data', storage)
    return result


class _CaseFoldable(Protocol):
    def casefold(self) -> str: ...


def _fold(value: object) -> str:
    """Accept objects whose casefold() returns an already case-folded string."""
    try:
        return cast(_CaseFoldable, value).casefold()
    except AttributeError, TypeError:
        raise TypeError(f'{type(value).__name__!r} object is not case-foldable') from None


def _contains_folded(storage: Container[str], value: object, /) -> bool:
    try:
        folded = cast(_CaseFoldable, value).casefold()
    except AttributeError, TypeError:
        return False
    return folded in storage


def _iter_folded(iterable: Iterable[str]) -> Iterable[str]:
    """Fold lazily and propagate conversion errors, or reuse already folded storage."""
    if isinstance(iterable, _CaseFoldSetOperations):
        return iterable._data

    # Create the iterator only when the set operation reaches this operand.
    def generator() -> Iterator[str]:
        yield from map(_fold, iterable)

    return generator()


def _iter_foldable(iterable: Iterable[object]) -> Iterable[str]:
    """Fold lazily, skipping non-foldable values, or reuse already folded storage."""
    if isinstance(iterable, _CaseFoldSetOperations):
        return iterable._data

    def generator() -> Iterator[str]:
        for value in iterable:
            try:
                folded = cast(_CaseFoldable, value).casefold()
            except AttributeError, TypeError:
                continue
            yield folded

    return generator()


def _folded(iterable: Iterable[str]) -> _SetStorage:
    """Materialize strictly folded keys or return the existing folded storage."""
    if isinstance(iterable, _CaseFoldSetOperations):
        return iterable._data
    return set(map(_fold, iterable))


class _CaseFoldSetOperations[S: _SetStorage](AbstractSet[str]):
    __slots__ = ()
    _data: S

    def _comparison_operand(self, other: object, /) -> AbstractSet[object] | None:
        if isinstance(other, _CaseFoldSetOperations):
            return other._data
        if isinstance(other, (set, frozenset, _DICT_KEYS_TYPE)):
            return other
        return None

    def __eq__(self, other: object, /) -> bool:
        members = self._comparison_operand(other)
        if members is None:
            return NotImplemented
        return self._data == members

    def __le__(self, other: AbstractSet[object], /) -> bool:
        members = self._comparison_operand(other)
        if members is None:
            return NotImplemented
        return self._data <= members

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        members = self._comparison_operand(other)
        if members is None:
            return NotImplemented
        return self._data < members

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        members = self._comparison_operand(other)
        if members is None:
            return NotImplemented
        return self._data >= members

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        members = self._comparison_operand(other)
        if members is None:
            return NotImplemented
        return self._data > members

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        if isinstance(other, _CaseFoldSetOperations):
            return self._data.isdisjoint(other._data)
        return not any(value in self for value in other)


class _CaseFoldSet[S: set[str] | frozenset[str]](_CaseFoldSetOperations[S]):
    @classmethod
    @abstractmethod
    def _from_storage(cls, storage: AbstractSet[str]) -> Self: ...

    def __contains__(self, value: object, /) -> bool:
        return _contains_folded(self._data, value)

    def __iter__(self, /) -> Iterator[str]:
        return iter(self._data)

    def __len__(self, /) -> int:
        return len(self._data)

    # Unlike AbstractSet, operations that add members must fold the input strings.
    def __or__(self, other: AbstractSet[str], /) -> Self:  # pyright: ignore[reportIncompatibleMethodOverride]
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data.union(_iter_folded(other)))

    __ror__ = __or__

    def __and__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data.intersection(_iter_foldable(other)))

    __rand__ = __and__

    def __sub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data.difference(_iter_foldable(other)))

    def __rsub__(self, other: AbstractSet[str], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(_folded(other) - self._data)

    def __xor__(self, other: AbstractSet[str], /) -> Self:  # pyright: ignore[reportIncompatibleMethodOverride]
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data ^ _folded(other))

    __rxor__ = __xor__

    def union(self, *others: Iterable[str]) -> Self:
        return self._from_storage(self._data.union(*map(_iter_folded, others)))

    def intersection(self, *others: Iterable[object]) -> Self:
        return self._from_storage(self._data.intersection(*map(_iter_foldable, others)))

    def difference(self, *others: Iterable[object]) -> Self:
        return self._from_storage(self._data.difference(*map(_iter_foldable, others)))

    def symmetric_difference(self, other: Iterable[str], /) -> Self:
        return self._from_storage(self._data.symmetric_difference(_iter_folded(other)))

    def issubset(self, other: Iterable[object], /) -> bool:
        return self._data.issubset(_iter_foldable(other))

    def issuperset(self, other: Iterable[object], /) -> bool:
        if isinstance(other, _CaseFoldSetOperations):
            return self._data.issuperset(other._data)
        return all(value in self for value in other)


class FrozenCaseFoldSet(_CaseFoldSet[frozenset[str]]):
    """An immutable string set with Unicode case-folded membership checks."""

    def __new__(cls, iterable: Iterable[str] = (), /) -> Self:
        self = super().__new__(cls)
        self._data = frozenset(_iter_folded(iterable))
        return self

    @property
    def casefolded(self) -> frozenset[str]:
        """The underlying set of case-folded strings."""
        return self._data

    @classmethod
    def _from_storage(cls, storage: AbstractSet[str]) -> Self:
        if cls is not FrozenCaseFoldSet:
            return cls(storage)
        result = super().__new__(cls)
        result._data = frozenset(storage)
        return result

    def __hash__(self, /) -> int:
        return hash(self._data)

    def copy(self, /) -> Self:
        return self if type(self) is FrozenCaseFoldSet else type(self)(self)

    def __repr__(self) -> str:
        return f'{type(self).__name__}{repr(self._data).removeprefix("frozenset")}'


class CaseFoldSet(_CaseFoldSet[set[str]], MutableSet[str]):
    """A mutable string set with Unicode case-folded membership checks."""

    def __new__(cls, *args: object, **kwargs: object) -> Self:
        self = super().__new__(cls)
        self._data = set()
        return self

    def __init__(self, iterable: Iterable[str] = (), /) -> None:
        self.clear()
        self.update(iterable)

    @property
    def casefolded(self) -> SetProxy[str]:
        """A live, read-only view of the case-folded strings."""
        return SetProxy(self._data)

    @classmethod
    def _from_storage(cls, storage: AbstractSet[str]) -> Self:
        if cls is not CaseFoldSet:
            return cls(storage)
        result = super().__new__(cls)
        result._data = storage if type(storage) is set else set(storage)
        return result

    def add(self, value: str, /) -> None:
        self._data.add(_fold(value))

    def discard(self, value: str, /) -> None:
        self._data.discard(_fold(value))

    def remove(self, value: str, /) -> None:
        self._data.remove(_fold(value))

    def pop(self, /) -> str:
        return self._data.pop()

    def clear(self, /) -> None:
        self._data.clear()

    def copy(self, /) -> Self:
        return self._from_storage(self._data.copy())

    def __copy__(self, /) -> Self:
        return _copy_with_storage(self, self._data.copy())

    def update(self, *others: Iterable[str]) -> None:
        self._data.update(*map(_iter_folded, others))

    def intersection_update(self, *others: Iterable[object]) -> None:
        self._data.intersection_update(*map(_iter_foldable, others))

    def difference_update(self, *others: Iterable[object]) -> None:
        self._data.difference_update(*map(_iter_foldable, others))

    def symmetric_difference_update(self, other: Iterable[str], /) -> None:
        self._data.symmetric_difference_update(_iter_folded(other))

    def __ior__(self, other: AbstractSet[str], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.update(other)
        return self

    def __iand__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.intersection_update(other)
        return self

    def __isub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.difference_update(other)
        return self

    def __ixor__(self, other: AbstractSet[str], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.symmetric_difference_update(other)
        return self

    def __repr__(self) -> str:
        values = repr(self._data) if self._data else ''
        return f'{type(self).__name__}({values})'


class CaseFoldMapping[VT](Mapping[str, VT]):
    """A mapping with Unicode case-folded string lookups.

    Subclasses provide a read-only casefolded mapping with already folded keys
    and ordinary, case-sensitive lookup.
    """

    __slots__ = ()

    @property
    @abstractmethod
    def casefolded(self) -> Mapping[str, VT]:
        """The normalized keys and their values, in iteration order."""
        ...

    def _get_folded_mapping(self) -> Mapping[str, VT]:
        return self.casefolded

    def __getitem__(self, key: str, /) -> VT:
        try:
            folded = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        return self._get_folded_mapping()[folded]

    def __eq__(self, other: object, /) -> bool:
        if isinstance(other, _CaseFoldDictBase):
            other = other._data  # noqa: SLF001
        elif isinstance(other, CaseFoldMapping):
            other = other.casefolded
            # Reflected comparison with a proxy can reverse the value operands.
            if not isinstance(other, DICT_TYPES):
                other = dict(other)
        elif not isinstance(other, DICT_TYPES):
            return NotImplemented
        return self._get_folded_mapping() == other

    def __contains__(self, key: object, /) -> bool:
        return _contains_folded(self._get_folded_mapping(), key)

    @overload
    def get(self, key: str, /) -> VT | None: ...

    @overload
    def get(self, key: str, /, default: VT) -> VT: ...

    @overload
    def get[T](self, key: str, /, default: T) -> VT | T: ...

    def get[T](self, key: str, /, default: T = None) -> VT | T:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            return default
        return self._get_folded_mapping().get(key, default)

    def __iter__(self) -> Iterator[str]:
        return iter(self._get_folded_mapping())

    def __len__(self) -> int:
        return len(self._get_folded_mapping())

    def keys(self) -> _CaseFoldKeys[VT]:
        return _CaseFoldKeys(self)

    def items(self) -> _CaseFoldItems[VT]:
        return _CaseFoldItems(self)

    def values(self) -> _CaseFoldValues[VT]:
        return _CaseFoldValues(self)


class _CaseFoldDictBase[VT, S: AnyDict[str, Any]](CaseFoldMapping[VT]):
    _data: S

    def _get_folded_mapping(self) -> S:
        # Read directly from storage without allocating a proxy for each lookup.
        return self._data

    def __reversed__(self) -> Iterator[str]:
        return reversed(self._data)

    def keys(self) -> _CaseFoldDictKeys[VT]:
        return _CaseFoldDictKeys(self)

    def items(self) -> _CaseFoldDictItems[VT]:
        return _CaseFoldDictItems(self)

    def values(self) -> _CaseFoldDictValues[VT]:
        return _CaseFoldDictValues(self)


class CaseFoldDict[VT](_CaseFoldDictBase[VT, dict[str, VT]], MutableMapping[str, VT]):
    """A mapping whose keys support Unicode case-folded lookups."""

    def __new__(cls, /, *args: object, **kwargs: object) -> Self:
        self = super().__new__(cls)
        self._data = {}
        return self

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        self.update(other, **kwargs)

    @classmethod
    def fromkeys[T = None](cls, iterable: Iterable[str], value: T = None, /) -> CaseFoldDict[T]:
        return cast(type[CaseFoldDict[T]], cls)(zip(iterable, repeat(value)))

    @property
    def casefolded(self) -> MappingProxy[str, VT]:
        """A live, read-only view of the mapping with case-folded keys."""
        return MappingProxy(self._data)

    def __setitem__(self, key: str, value: VT, /) -> None:
        self._data[_fold(key)] = value

    def __delitem__(self, key: str, /) -> None:
        try:
            folded = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        del self._data[folded]

    def update(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        if isinstance(other, _CaseFoldDictBase):
            self._data.update(other._data)  # noqa: SLF001
        elif isinstance(other, CaseFoldMapping):
            self._data.update(other.casefolded)
        elif type(other) is dict or (sys.version_info >= (3, 15) and type(other) is frozendict):
            for key, value in other.items():
                self[key] = value
        else:
            super().update(other)
        for key, value in kwargs.items():
            self[key] = value

    @overload
    def setdefault[T](
        self: CaseFoldDict[T | None], key: str, default: None = None, /
    ) -> T | None: ...

    @overload
    def setdefault(self, key: str, default: VT, /) -> VT: ...

    def setdefault[T](self: CaseFoldDict[T], key: str, default: T | None = None, /) -> T | None:
        return self._data.setdefault(_fold(key), cast(T, default))

    @overload
    def pop(self, key: str, /) -> VT: ...

    @overload
    def pop(self, key: str, /, default: VT) -> VT: ...

    @overload
    def pop[T](self, key: str, /, default: T) -> VT | T: ...

    def pop[T](self, key: str, /, default: T | Missing = _MISSING) -> VT | T:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            if default is _MISSING:
                raise KeyError(key) from None
            return default
        if default is _MISSING:
            return self._data.pop(key)
        return self._data.pop(key, default)

    def popitem(self, /) -> tuple[str, VT]:
        return self._data.popitem()

    @overload
    def __or__(self, other: Mapping[str, VT], /) -> Self: ...

    @overload
    def __or__[T](self, other: Mapping[str, T], /) -> CaseFoldDict[VT | T]: ...

    def __or__[T](self, other: Mapping[str, T], /) -> CaseFoldDict[VT | T]:
        if not isinstance(other, Mapping):
            return NotImplemented
        result = cast(CaseFoldDict[VT | T], self.copy())
        result.update(other)
        return result

    @overload
    def __ror__(self, other: Mapping[str, VT], /) -> Self: ...

    @overload
    def __ror__[T](self, other: Mapping[str, T], /) -> CaseFoldDict[VT | T]: ...

    def __ror__[T](self, other: Mapping[str, T], /) -> CaseFoldDict[VT | T]:
        if not isinstance(other, Mapping):
            return NotImplemented
        result = cast(type[CaseFoldDict[VT | T]], type(self))(other)
        result.update(self)
        return result

    def __ior__(self, other: _UpdateSource[VT], /) -> Self:
        self.update(other)
        return self

    def clear(self, /) -> None:
        self._data.clear()

    def copy(self, /) -> Self:
        return type(self)(self)

    def __copy__(self, /) -> Self:
        return _copy_with_storage(self, self._data.copy())

    @recursive_repr()
    def __repr__(self) -> str:
        return f'{type(self).__name__}({self._data!r})'


if sys.version_info >= (3, 15):

    class FrozenCaseFoldDict[VT](_CaseFoldDictBase[VT, frozendict[str, VT]]):
        """An owned, read-only snapshot with Unicode case-folded key lookup."""

        def __new__(cls, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> Self:
            if cls is FrozenCaseFoldDict and type(other) is cls and not kwargs:
                return other
            self = super().__new__(cls)
            if isinstance(other, FrozenCaseFoldDict) and not kwargs:
                data = other._data
            else:
                if not isinstance(other, CaseFoldDict) or kwargs:
                    other = CaseFoldDict(other, **kwargs)
                # Pyright 1.1.414 bundles a stale frozendict constructor stub.
                data = frozendict(other._data)  # noqa: SLF001  # pyright: ignore[reportCallIssue]
            self._data = data
            return self

        @classmethod
        def fromkeys[T = None](
            cls, iterable: Iterable[str], value: T = None, /
        ) -> FrozenCaseFoldDict[T]:
            return cast(type[FrozenCaseFoldDict[T]], cls)(zip(iterable, repeat(value)))

        @property
        def casefolded(self) -> frozendict[str, VT]:
            """The underlying mapping with case-folded keys."""
            return self._data

        def __hash__(self, /) -> int:
            return hash(self._data)

        def copy(self, /) -> Self:
            return self if type(self) is FrozenCaseFoldDict else type(self)(self)

        def _merge[T](
            self, left: Mapping[str, VT | T], right: Mapping[str, VT | T]
        ) -> FrozenCaseFoldDict[VT | T]:
            merged: CaseFoldDict[VT | T] = CaseFoldDict(left)
            merged.update(right)
            return cast(type[FrozenCaseFoldDict[VT | T]], type(self))(merged)

        @overload
        def __or__(self, other: Mapping[str, VT], /) -> Self: ...

        @overload
        def __or__[T](self, other: Mapping[str, T], /) -> FrozenCaseFoldDict[VT | T]: ...

        def __or__[T](self, other: Mapping[str, T], /) -> FrozenCaseFoldDict[VT | T]:
            if not isinstance(other, Mapping):
                return NotImplemented
            return self._merge(self, other)

        @overload
        def __ror__(self, other: Mapping[str, VT], /) -> Self: ...

        @overload
        def __ror__[T](self, other: Mapping[str, T], /) -> FrozenCaseFoldDict[VT | T]: ...

        def __ror__[T](self, other: Mapping[str, T], /) -> FrozenCaseFoldDict[VT | T]:
            if not isinstance(other, Mapping):
                return NotImplemented
            return self._merge(other, self)

        @recursive_repr()
        def __repr__(self) -> str:
            return f'{type(self).__name__}{repr(self._data).removeprefix("frozendict")}'


class _CaseFoldKeysOperations(_CaseFoldSetOperations[KeysView[str]]):
    __slots__ = ()

    def _result(self, storage: AbstractSet[str]) -> CaseFoldSet:
        return CaseFoldSet._from_storage(storage)  # noqa: SLF001

    # The same folding constraint applies to keys views with iterable operands.
    def __or__(self, other: Iterable[str], /) -> CaseFoldSet:  # pyright: ignore[reportIncompatibleMethodOverride]
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data | _iter_folded(other))

    def __ror__(self, other: Iterable[str], /) -> CaseFoldSet:
        return self.__or__(other)

    def __and__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data & _iter_foldable(other))

    def __rand__(self, other: Iterable[object], /) -> CaseFoldSet:
        return self.__and__(other)

    def __sub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data - _iter_foldable(other))

    def __rsub__(self, other: Iterable[str], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(_folded(other) - self._data)

    def __xor__(self, other: Iterable[str], /) -> CaseFoldSet:  # pyright: ignore[reportIncompatibleMethodOverride]
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data ^ _folded(other))

    def __rxor__(self, other: Iterable[str], /) -> CaseFoldSet:
        return self.__xor__(other)


class _CaseFoldKeys[VT](_CaseFoldKeysOperations, KeysView[str]):
    __slots__ = ('_data',)
    _mapping: Mapping[str, VT]

    def __init__(self, mapping: CaseFoldMapping[VT]) -> None:
        super().__init__(mapping)
        self._data = mapping._get_folded_mapping().keys()  # noqa: SLF001

    def __contains__(self, key: object, /) -> bool:
        return _contains_folded(self._data, key)

    def __iter__(self) -> Iterator[str]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    @property
    def mapping(self) -> Mapping[str, VT]:
        return MappingProxy(self._mapping)


def _unwrap_items[T](other: T, /) -> T | ItemsView[str, object]:
    return other._data if isinstance(other, _CaseFoldItems) else other


def _items_set_operand[T](other: Iterable[T], /) -> Iterable[T]:
    # ABC symmetric difference uses both operands' subtraction and union.
    # Keep item tuples out of the string-folding operators on sets and keys views.
    if isinstance(other, (_CaseFoldItems, _CaseFoldSetOperations)):
        return cast(Iterable[T], other._data)
    return other


# ItemsView is covariant. Its set operators return fresh, independent sets.
_VT_co = TypeVar('_VT_co', covariant=True)


class _TupleItemsView(ItemsView[str, _VT_co]):
    """Keep ABC set operations from unpacking arbitrary iterables as key/value pairs."""

    __slots__ = ()

    def __contains__(self, item: object, /) -> bool:
        return isinstance(item, tuple) and len(item) == 2 and super().__contains__(item)


class _CaseFoldItems(ItemsView[str, _VT_co]):
    __slots__ = ('_data',)
    _mapping: Mapping[str, _VT_co]

    def __init__(self, mapping: CaseFoldMapping[_VT_co]) -> None:
        super().__init__(mapping)
        folded = mapping._get_folded_mapping()  # noqa: SLF001
        items = folded.items()
        if type(items).__contains__ is ItemsView.__contains__:
            items = _TupleItemsView(folded)
        self._data = items

    def __contains__(self, item: object, /) -> bool:
        if not isinstance(item, tuple) or len(item) != 2:
            return False
        key, value = item
        try:
            folded = cast(_CaseFoldable, key).casefold()
        except AttributeError, TypeError:
            return False
        return (folded, value) in self._data

    def __iter__(self) -> Iterator[tuple[str, _VT_co]]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    @property
    def mapping(self) -> Mapping[str, _VT_co]:
        return MappingProxy(self._mapping)

    def __eq__(self, other: object, /) -> bool:
        return self._data.__eq__(_unwrap_items(other))

    def __ne__(self, other: object, /) -> bool:
        return self._data.__ne__(_unwrap_items(other))

    def __le__(self, other: AbstractSet[object], /) -> bool:
        return self._data.__le__(_unwrap_items(other))

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        return self._data.__lt__(_unwrap_items(other))

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        return self._data.__ge__(_unwrap_items(other))

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        return self._data.__gt__(_unwrap_items(other))

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        return self._data.isdisjoint(_items_set_operand(other))

    def __and__(self, other: Iterable[object], /) -> set[tuple[str, _VT_co]]:
        return self._data & _items_set_operand(other)

    def __rand__[T](self, other: Iterable[T], /) -> set[T]:
        return self._data.__rand__(_items_set_operand(other))

    def __or__[T](self, other: Iterable[T], /) -> set[tuple[str, _VT_co] | T]:
        return self._data | _items_set_operand(other)

    def __ror__[T](self, other: Iterable[T], /) -> set[tuple[str, _VT_co] | T]:
        return self._data.__ror__(_items_set_operand(other))

    def __sub__(self, other: Iterable[object], /) -> set[tuple[str, _VT_co]]:
        return self._data - _items_set_operand(other)

    def __rsub__[T](self, other: Iterable[T], /) -> set[T]:
        return self._data.__rsub__(_items_set_operand(other))

    def __xor__[T](self, other: Iterable[T], /) -> set[tuple[str, _VT_co] | T]:
        return self._data ^ _items_set_operand(other)

    def __rxor__[T](self, other: Iterable[T], /) -> set[tuple[str, _VT_co] | T]:
        return self._data.__rxor__(_items_set_operand(other))


class _CaseFoldValues[VT](ValuesView[VT]):
    __slots__ = ('_data',)
    _mapping: Mapping[str, VT]

    def __init__(self, mapping: CaseFoldMapping[VT]) -> None:
        super().__init__(mapping)
        self._data = mapping._get_folded_mapping().values()  # noqa: SLF001

    def __contains__(self, value: object, /) -> bool:
        return value in self._data

    def __iter__(self) -> Iterator[VT]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    @property
    def mapping(self) -> Mapping[str, VT]:
        return MappingProxy(self._mapping)


# A proxy is reversible only when the mapping it wraps supports reversed().
class _CaseFoldDictView[VT]:
    __slots__ = ()
    _mapping: Mapping[str, VT]

    @property
    def mapping(self) -> MappingProxy[str, VT]:
        return MappingProxy(self._mapping)


class _CaseFoldDictKeys[VT](_CaseFoldDictView[VT], _CaseFoldKeys[VT]):
    __slots__ = ()

    def __reversed__(self) -> Iterator[str]:
        return reversed(cast(Reversible[str], self._data))


class _CaseFoldDictItems(_CaseFoldDictView[_VT_co], _CaseFoldItems[_VT_co]):
    __slots__ = ()

    def __reversed__(self) -> Iterator[tuple[str, _VT_co]]:
        return reversed(cast(Reversible[tuple[str, _VT_co]], self._data))


class _CaseFoldDictValues[VT](_CaseFoldDictView[VT], _CaseFoldValues[VT]):
    __slots__ = ()

    def __reversed__(self) -> Iterator[VT]:
        return reversed(cast(Reversible[VT], self._data))
