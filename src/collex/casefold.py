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
from typing import TYPE_CHECKING, Protocol, Self, cast, overload

from .proxy import MappingProxy, SetProxy

if TYPE_CHECKING:
    from _typeshed import SupportsKeysAndGetItem
else:
    from collections.abc import Mapping as SupportsKeysAndGetItem

_MISSING = sentinel('_MISSING')

type _Item[T] = tuple[str, T]
type _UpdateSource[T] = SupportsKeysAndGetItem[str, T] | Iterable[_Item[T]]
type _SetStorage = set[str] | frozenset[str] | KeysView[str]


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


def _iter_folded(values: Iterable[str]) -> Iterable[str]:
    if isinstance(values, _CaseFoldSetOperations):
        return values._data

    # Create the iterator only when the set operation reaches this operand.
    def generator() -> Iterator[str]:
        yield from map(_fold, values)

    return generator()


def _iter_casefoldable(values: Iterable[object]) -> Iterable[str]:
    if isinstance(values, _CaseFoldSetOperations):
        return values._data

    def generator() -> Iterator[str]:
        for value in values:
            try:
                folded = cast(_CaseFoldable, value).casefold()
            except AttributeError, TypeError:
                continue
            yield folded

    return generator()


def _folded(values: Iterable[str]) -> _SetStorage:
    if isinstance(values, _CaseFoldSetOperations):
        return values._data
    return set(map(_fold, values))


class _CaseFoldSetOperations[S: _SetStorage](AbstractSet[str]):
    __slots__ = ()
    _data: S

    def __eq__(self, other: object, /) -> bool:
        if not isinstance(other, _CaseFoldSetOperations):
            return NotImplemented
        return self._data == other._data

    def __le__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldSetOperations):
            return NotImplemented
        return self._data <= other._data

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldSetOperations):
            return NotImplemented
        return self._data < other._data

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldSetOperations):
            return NotImplemented
        return self._data >= other._data

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldSetOperations):
            return NotImplemented
        return self._data > other._data

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        if isinstance(other, _CaseFoldSetOperations):
            return self._data.isdisjoint(other._data)
        return not any(value in self for value in other)


class _CaseFoldSet[S: set[str] | frozenset[str]](_CaseFoldSetOperations[S]):
    @classmethod
    @abstractmethod
    def _from_storage(cls, members: AbstractSet[str]) -> Self: ...

    def __contains__(self, value: object, /) -> bool:
        return _contains_folded(self._data, value)

    def __iter__(self, /) -> Iterator[str]:
        return iter(self._data)

    def __len__(self, /) -> int:
        return len(self._data)

    def __or__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data.union(_iter_folded(cast(Iterable[str], other))))

    __ror__ = __or__

    def __and__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data.intersection(_iter_casefoldable(other)))

    __rand__ = __and__

    def __sub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data.difference(_iter_casefoldable(other)))

    def __rsub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(_folded(cast(Iterable[str], other)) - self._data)

    def __xor__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._from_storage(self._data ^ _folded(cast(Iterable[str], other)))

    __rxor__ = __xor__

    def union(self, *others: Iterable[str]) -> Self:
        return self._from_storage(self._data.union(*map(_iter_folded, others)))

    def intersection(self, *others: Iterable[object]) -> Self:
        return self._from_storage(self._data.intersection(*map(_iter_casefoldable, others)))

    def difference(self, *others: Iterable[object]) -> Self:
        return self._from_storage(self._data.difference(*map(_iter_casefoldable, others)))

    def symmetric_difference(self, other: Iterable[str], /) -> Self:
        return self._from_storage(self._data.symmetric_difference(_iter_folded(other)))

    def issubset(self, other: Iterable[object], /) -> bool:
        return self._data.issubset(_iter_casefoldable(other))

    def issuperset(self, other: Iterable[object], /) -> bool:
        if isinstance(other, _CaseFoldSetOperations):
            return self._data.issuperset(other._data)
        return all(value in self for value in other)


class _FrozenData:
    __slots__ = ()

    def __setattr__(self, name: str, value: object) -> None:
        if name == '_data' and hasattr(self, '_data'):
            raise AttributeError('_data is read-only')
        super().__setattr__(name, value)

    def __delattr__(self, name: str) -> None:
        if name == '_data':
            raise AttributeError('_data is read-only')
        super().__delattr__(name)


class FrozenCaseFoldSet(_FrozenData, _CaseFoldSet[frozenset[str]]):
    """An immutable string set with Unicode case-folded membership checks."""

    __slots__ = ('_data',)

    def __init__(self, values: Iterable[str] = (), /) -> None:
        self._data = frozenset(_iter_folded(values))

    @property
    def casefolded(self) -> frozenset[str]:
        """The underlying set of case-folded strings."""
        return self._data

    @classmethod
    def _from_storage(cls, members: AbstractSet[str]) -> Self:
        if cls is not FrozenCaseFoldSet:
            return cls(members)
        result = cls.__new__(cls)
        result._data = frozenset(members)
        return result

    def __hash__(self, /) -> int:
        return hash(self._data)

    def copy(self, /) -> Self:
        return self if type(self) is FrozenCaseFoldSet else type(self)(self)

    def __repr__(self) -> str:
        return f'{type(self).__name__}{repr(self._data).removeprefix("frozenset")}'


class CaseFoldSet(_CaseFoldSet[set[str]], MutableSet[str]):
    """A mutable string set with Unicode case-folded membership checks."""

    def __init__(self, values: Iterable[str] = (), /) -> None:
        self._data = set(_iter_folded(values))

    @property
    def casefolded(self) -> SetProxy[str]:
        """A live, read-only view of the case-folded strings."""
        return SetProxy(self._data)

    @classmethod
    def _from_storage(cls, members: AbstractSet[str]) -> Self:
        if cls is not CaseFoldSet:
            return cls(members)
        result = cls.__new__(cls)
        result._data = members if type(members) is set else set(members)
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

    def update(self, *others: Iterable[str]) -> None:
        for other in others:
            self._data.update(_iter_folded(other))

    def intersection_update(self, *others: Iterable[object]) -> None:
        self._data.intersection_update(*map(_iter_casefoldable, others))

    def difference_update(self, *others: Iterable[object]) -> None:
        for other in others:
            self._data.difference_update(_iter_casefoldable(other))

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


class _CaseFoldMapping[VT](Mapping[str, VT]):
    if TYPE_CHECKING:

        @property
        def _data(self) -> dict[str, VT] | frozendict[str, VT]: ...

    @abstractmethod
    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None: ...

    def __getitem__(self, key: str, /) -> VT:
        try:
            folded = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        return self._data[folded]

    def __eq__(self, other: object, /) -> bool:
        if not isinstance(other, _CaseFoldMapping):
            return NotImplemented
        return self._data == other._data

    def __contains__(self, key: object, /) -> bool:
        return _contains_folded(self._data, key)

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
        return self._data.get(key, default)

    def __iter__(self) -> Iterator[str]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    def __reversed__(self) -> Iterator[str]:
        return reversed(self._data)

    def keys(self) -> _CaseFoldKeys[VT]:
        return _CaseFoldKeys(self)

    def items(self) -> ItemsView[str, VT]:
        return _CaseFoldItems(self)

    def values(self) -> _CaseFoldValues[VT]:
        return _CaseFoldValues(self)

    @classmethod
    def fromkeys(cls, iterable: Iterable[str], value: VT = None, /) -> Self:
        return cls(zip(iterable, repeat(value)))


class CaseFoldDict[VT](_CaseFoldMapping[VT], MutableMapping[str, VT]):
    """A mapping whose keys support Unicode case-folded lookups."""

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        self._data: dict[str, VT] = {}
        self.update(other, **kwargs)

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
        if isinstance(other, _CaseFoldMapping):
            self._data.update(other._data)  # noqa: SLF001
        elif type(other) is dict or type(other) is frozendict:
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

    def pop[T](self, key: str, /, default: T | _MISSING = _MISSING) -> VT | T:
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

    def __or__(self, other: Mapping[str, VT], /) -> Self:
        if not isinstance(other, Mapping):
            return NotImplemented
        result = self.copy()
        result.update(other)
        return result

    def __ror__(self, other: Mapping[str, VT], /) -> Self:
        if not isinstance(other, Mapping):
            return NotImplemented
        result = type(self)(other)
        result.update(self)
        return result

    def __ior__(self, other: _UpdateSource[VT], /) -> Self:
        self.update(other)
        return self

    def clear(self, /) -> None:
        self._data.clear()

    def copy(self, /) -> Self:
        return type(self)(self)

    @recursive_repr()
    def __repr__(self) -> str:
        return f'{type(self).__name__}({self._data!r})'


class FrozenCaseFoldDict[VT](_CaseFoldMapping[VT]):
    """An owned, read-only snapshot with Unicode case-folded key lookup."""

    __slots__ = ('__data',)

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        if isinstance(other, FrozenCaseFoldDict) and not kwargs:
            data = other._data
        else:
            normalized = CaseFoldDict(other, **kwargs)
            # Pyright 1.1.414 bundles a stale frozendict constructor stub.
            data = frozendict(normalized._data)  # noqa: SLF001  # pyright: ignore[reportCallIssue]
        if hasattr(self, '_data'):
            raise AttributeError('_data is read-only')
        self.__data: frozendict[str, VT] = data

    @property
    def _data(self) -> frozendict[str, VT]:
        return self.__data

    @property
    def casefolded(self) -> frozendict[str, VT]:
        """The underlying mapping with case-folded keys."""
        return self._data

    def __hash__(self, /) -> int:
        return hash(self._data)

    def copy(self, /) -> Self:
        return self if type(self) is FrozenCaseFoldDict else type(self)(self)

    def _merge(self, left: Mapping[str, VT], right: Mapping[str, VT]) -> Self:
        merged = CaseFoldDict(left)
        merged.update(right)
        return type(self)(merged)

    def __or__(self, other: Mapping[str, VT], /) -> Self:
        if not isinstance(other, Mapping):
            return NotImplemented
        return self._merge(self, other)

    def __ror__(self, other: Mapping[str, VT], /) -> Self:
        if not isinstance(other, Mapping):
            return NotImplemented
        return self._merge(other, self)

    @recursive_repr()
    def __repr__(self) -> str:
        return f'{type(self).__name__}{repr(self._data).removeprefix("frozendict")}'


class _CaseFoldKeysOperations(_CaseFoldSetOperations[KeysView[str]]):
    __slots__ = ()

    def _result(self, members: AbstractSet[str]) -> CaseFoldSet:
        return CaseFoldSet._from_storage(members)  # noqa: SLF001

    def __or__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data | _iter_folded(cast(Iterable[str], other)))

    __ror__ = __or__

    def __and__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data & _iter_casefoldable(other))

    __rand__ = __and__

    def __sub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data - _iter_casefoldable(other))

    def __rsub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(_folded(cast(Iterable[str], other)) - self._data)

    def __xor__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._data ^ _folded(cast(Iterable[str], other)))

    __rxor__ = __xor__


class _CaseFoldKeys[V](_CaseFoldKeysOperations, KeysView[str]):
    __slots__ = ('_data',)
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)
        self._data = mapping._data.keys()  # noqa: SLF001

    def __contains__(self, key: object, /) -> bool:
        return _contains_folded(self._data, key)

    def __iter__(self) -> Iterator[str]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    def __reversed__(self) -> Iterator[str]:
        return reversed(cast(Reversible[str], self._data))

    @property
    def mapping(self) -> MappingProxy[str, V]:
        return MappingProxy(self._mapping)


def _unwrap_items[T](other: T, /) -> T | ItemsView[str, object]:
    return other._data if isinstance(other, _CaseFoldItems) else other


class _CaseFoldItems[V](ItemsView[str, V]):
    __slots__ = ('_data',)
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)
        self._data: ItemsView[str, V] = mapping._data.items()  # noqa: SLF001

    def __contains__(self, item: object, /) -> bool:
        if not isinstance(item, tuple) or len(item) != 2:
            return False
        key, value = item
        try:
            folded = cast(_CaseFoldable, key).casefold()
        except AttributeError, TypeError:
            return False
        return (folded, value) in self._data

    def __iter__(self) -> Iterator[tuple[str, V]]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    def __reversed__(self) -> Iterator[tuple[str, V]]:
        return reversed(cast(Reversible[tuple[str, V]], self._data))

    @property
    def mapping(self) -> MappingProxy[str, V]:
        return MappingProxy(self._mapping)

    def __eq__(self, other: object, /) -> bool:
        if not isinstance(other, _CaseFoldItems):
            return NotImplemented
        return self._data == other._data

    def __le__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldItems):
            return NotImplemented
        return self._data <= other._data

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldItems):
            return NotImplemented
        return self._data < other._data

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldItems):
            return NotImplemented
        return self._data >= other._data

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        if not isinstance(other, _CaseFoldItems):
            return NotImplemented
        return self._data > other._data

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        return self._data.isdisjoint(_unwrap_items(other))

    def __and__(self, other: Iterable[object], /) -> set[tuple[str, V]]:
        return self._data & _unwrap_items(other)

    def __rand__[T](self, other: Iterable[T], /) -> set[T]:
        return self._data.__rand__(cast(Iterable[T], _unwrap_items(other)))

    def __or__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._data | cast(Iterable[T], _unwrap_items(other))

    def __ror__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._data.__ror__(cast(Iterable[T], _unwrap_items(other)))

    def __sub__(self, other: Iterable[object], /) -> set[tuple[str, V]]:
        return self._data - _unwrap_items(other)

    def __rsub__[T](self, other: Iterable[T], /) -> set[T]:
        return self._data.__rsub__(cast(Iterable[T], _unwrap_items(other)))

    def __xor__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._data ^ cast(Iterable[T], _unwrap_items(other))

    def __rxor__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._data.__rxor__(cast(Iterable[T], _unwrap_items(other)))


class _CaseFoldValues[V](ValuesView[V]):
    __slots__ = ('_data',)
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)
        self._data = mapping._data.values()  # noqa: SLF001

    def __contains__(self, value: object, /) -> bool:
        return value in self._data

    def __iter__(self) -> Iterator[V]:
        return iter(self._data)

    def __len__(self) -> int:
        return len(self._data)

    def __reversed__(self) -> Iterator[V]:
        return reversed(cast(Reversible[V], self._data))

    @property
    def mapping(self) -> MappingProxy[str, V]:
        return MappingProxy(self._mapping)
