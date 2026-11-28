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
from types import MappingProxyType
from typing import TYPE_CHECKING, Protocol, Self, cast, overload

if TYPE_CHECKING:
    from _typeshed import SupportsKeysAndGetItem
else:
    from collections.abc import Mapping as SupportsKeysAndGetItem

_MISSING = sentinel('_MISSING')

type _Item[T] = tuple[str, T]
type _UpdateSource[T] = SupportsKeysAndGetItem[str, T] | Iterable[_Item[T]]
type _SetStorage = set[str] | frozenset[str] | KeysView[str]


class _CaseFoldable[T](Protocol):
    def casefold(self) -> T: ...


def _fold(value: str) -> str:
    try:
        return cast(_CaseFoldable[str], value).casefold()
    except AttributeError, TypeError:
        raise TypeError(f'{type(value).__name__!r} object is not case-foldable') from None


def _contains_folded(storage: Container[str], value: object, /) -> bool:
    try:
        folded = cast(_CaseFoldable[str], value).casefold()
    except AttributeError, TypeError:
        return False
    return folded in storage


def _iter_folded(values: Iterable[str]) -> Iterable[str]:
    if isinstance(values, _CaseFoldSetOperations):
        return values._storage

    # Create the iterator only when the set operation reaches this operand.
    def generator() -> Iterator[str]:
        yield from map(_fold, values)

    return generator()


def _iter_casefoldable(values: Iterable[object]) -> Iterable[str]:
    if isinstance(values, _CaseFoldSetOperations):
        return values._storage

    def generator() -> Iterator[str]:
        for value in values:
            try:
                folded = cast(_CaseFoldable[str], value).casefold()
            except AttributeError, TypeError:
                continue
            yield folded

    return generator()


def _folded(values: Iterable[str]) -> _SetStorage:
    if isinstance(values, _CaseFoldSetOperations):
        return values._storage
    return set(map(_fold, values))


def _unwrap_set[T](other: T, /) -> T | _SetStorage:
    return other._storage if isinstance(other, _CaseFoldSetOperations) else other


class _CaseFoldSetOperations(AbstractSet[str]):
    __slots__ = ()

    @property
    @abstractmethod
    def _storage(self) -> _SetStorage: ...

    def __eq__(self, other: object, /) -> bool:
        return self._storage == _unwrap_set(other)

    def __le__(self, other: AbstractSet[object], /) -> bool:
        return self._storage <= _unwrap_set(other)

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        return self._storage < _unwrap_set(other)

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        return self._storage >= _unwrap_set(other)

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        return self._storage > _unwrap_set(other)

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        if isinstance(other, _CaseFoldSetOperations):
            return self._storage.isdisjoint(other._storage)
        return not any(value in self for value in other)


class _CaseFoldSet[S: set[str] | frozenset[str]](_CaseFoldSetOperations):
    _data: S

    @classmethod
    @abstractmethod
    def _from_storage(cls, members: AbstractSet[str]) -> Self: ...

    @property
    def _storage(self) -> _SetStorage:
        return self._data

    def __contains__(self, value: object, /) -> bool:
        return _contains_folded(self._storage, value)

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
            return self._data.issuperset(other._storage)
        return all(value in self for value in other)


class FrozenCaseFoldSet(_CaseFoldSet[frozenset[str]]):
    """An immutable string set with Unicode case-folded membership checks."""

    def __init__(self, values: Iterable[str] = (), /) -> None:
        self._data = frozenset(_iter_folded(values))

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


def _unwrap_mapping(other: object, /) -> object:
    return other._storage if isinstance(other, _CaseFoldMapping) else other


class _CaseFoldMapping[VT](Mapping[str, VT]):
    @abstractmethod
    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None: ...

    @property
    @abstractmethod
    def _storage(self) -> dict[str, VT] | frozendict[str, VT]: ...

    def __getitem__(self, key: str, /) -> VT:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        return self._storage[key]

    def __eq__(self, other: object, /) -> bool:
        return self._storage == _unwrap_mapping(other)

    def __contains__(self, key: object, /) -> bool:
        return _contains_folded(self._storage, key)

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
        return self._storage.get(key, default)

    def __iter__(self) -> Iterator[str]:
        return iter(self._storage)

    def __len__(self) -> int:
        return len(self._storage)

    def __reversed__(self) -> Iterator[str]:
        return reversed(self._storage)

    def keys(self) -> _CaseFoldKeys[VT]:
        return _CaseFoldKeys(self)

    def items(self) -> ItemsView[str, VT]:
        return _CaseFoldItems(self)

    def values(self) -> ValuesView[VT]:
        return self._storage.values()

    @classmethod
    def fromkeys(cls, iterable: Iterable[str], value: VT = None, /) -> Self:
        return cls(zip(iterable, repeat(value)))


class CaseFoldDict[VT](_CaseFoldMapping[VT], MutableMapping[str, VT]):
    """A mapping whose keys support Unicode case-folded lookups."""

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        self._data: dict[str, VT] = {}
        self.update(other, **kwargs)

    @property
    def _storage(self) -> dict[str, VT]:
        return self._data

    def __setitem__(self, key: str, value: VT, /) -> None:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            raise TypeError(f'{type(key).__name__!r} object is not case-foldable') from None
        self._data[key] = value

    def __delitem__(self, key: str, /) -> None:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        del self._data[key]

    def update(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        if isinstance(other, _CaseFoldMapping):
            self._data.update(other._storage)  # noqa: SLF001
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
        if type(self) is not CaseFoldDict:
            return super().setdefault(key, cast(T, default))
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

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        if isinstance(other, FrozenCaseFoldDict) and not kwargs:
            self._data = other._data
        else:
            normalized = CaseFoldDict(other, **kwargs)
            # Pyright 1.1.414 bundles a stale frozendict constructor stub.
            self._data = frozendict(normalized._storage)  # noqa: SLF001  # pyright: ignore[reportCallIssue]

    @property
    def _storage(self) -> frozendict[str, VT]:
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


class _CaseFoldKeysOperations(_CaseFoldSetOperations):
    __slots__ = ()

    @property
    @abstractmethod
    def _storage(self) -> KeysView[str]: ...

    def _result(self, members: AbstractSet[str]) -> CaseFoldSet:
        return CaseFoldSet._from_storage(members)  # noqa: SLF001

    def __or__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._storage | _iter_folded(cast(Iterable[str], other)))

    __ror__ = __or__

    def __and__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._storage & _iter_casefoldable(other))

    __rand__ = __and__

    def __sub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._storage - _iter_casefoldable(other))

    def __rsub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(_folded(cast(Iterable[str], other)) - self._storage)

    def __xor__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._storage ^ _folded(cast(Iterable[str], other)))

    __rxor__ = __xor__


class _CaseFoldKeys[V](_CaseFoldKeysOperations, KeysView[str]):
    __slots__ = ('_data',)
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)
        self._data = mapping._storage.keys()  # noqa: SLF001

    @property
    def _storage(self) -> KeysView[str]:
        return self._data

    def __contains__(self, key: object, /) -> bool:
        return _contains_folded(self._storage, key)

    def __iter__(self) -> Iterator[str]:
        return iter(self._storage)

    def __len__(self) -> int:
        return len(self._storage)

    def __reversed__(self) -> Iterator[str]:
        return reversed(cast(Reversible[str], self._storage))

    @property
    def mapping(self) -> MappingProxyType[str, V]:
        return MappingProxyType(self._mapping)


def _unwrap_items[T](other: T, /) -> T | ItemsView[str, object]:
    return other._storage if isinstance(other, _CaseFoldItems) else other


class _CaseFoldItems[V](ItemsView[str, V]):
    __slots__ = ('_data',)
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)
        self._data = mapping._storage.items()  # noqa: SLF001

    @property
    def _storage(self) -> ItemsView[str, V]:
        return self._data

    def __contains__(self, item: object, /) -> bool:
        if not isinstance(item, tuple) or len(item) != 2:
            return False
        key, value = item
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            return False
        return (key, value) in self._storage

    def __iter__(self) -> Iterator[tuple[str, V]]:
        return iter(self._storage)

    def __len__(self) -> int:
        return len(self._storage)

    def __reversed__(self) -> Iterator[tuple[str, V]]:
        return reversed(cast(Reversible[tuple[str, V]], self._storage))

    @property
    def mapping(self) -> MappingProxyType[str, V]:
        return MappingProxyType(self._mapping)

    def __eq__(self, other: object, /) -> bool:
        return self._storage == _unwrap_items(other)

    def __le__(self, other: AbstractSet[object], /) -> bool:
        return self._storage <= _unwrap_items(other)

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        return self._storage < _unwrap_items(other)

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        return self._storage >= _unwrap_items(other)

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        return self._storage > _unwrap_items(other)

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        return self._storage.isdisjoint(_unwrap_items(other))

    def __and__(self, other: Iterable[object], /) -> set[tuple[str, V]]:
        return self._storage & _unwrap_items(other)

    def __rand__[T](self, other: Iterable[T], /) -> set[T]:
        return self._storage.__rand__(cast(Iterable[T], _unwrap_items(other)))

    def __or__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._storage | cast(Iterable[T], _unwrap_items(other))

    def __ror__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._storage.__ror__(cast(Iterable[T], _unwrap_items(other)))

    def __sub__(self, other: Iterable[object], /) -> set[tuple[str, V]]:
        return self._storage - _unwrap_items(other)

    def __rsub__[T](self, other: Iterable[T], /) -> set[T]:
        return self._storage.__rsub__(cast(Iterable[T], _unwrap_items(other)))

    def __xor__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._storage ^ cast(Iterable[T], _unwrap_items(other))

    def __rxor__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        return self._storage.__rxor__(cast(Iterable[T], _unwrap_items(other)))
