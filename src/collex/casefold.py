from abc import abstractmethod
from collections.abc import (
    Callable,
    ItemsView,
    Iterable,
    Iterator,
    KeysView,
    Mapping,
    MutableMapping,
    MutableSet,
    Set as AbstractSet,
    ValuesView,
)
from itertools import repeat
from operator import eq, ge, gt, le, lt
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
type _FoldedMembers = set[str] | frozenset[str] | KeysView[str]
type _Comparable = AbstractSet[object] | int


class _CaseFoldable[T](Protocol):
    def casefold(self) -> T: ...


def _fold(value: str) -> str:
    try:
        return cast(_CaseFoldable[str], value).casefold()
    except AttributeError, TypeError:
        raise TypeError(f'{type(value).__name__!r} object is not case-foldable') from None


def _iter_folded(values: Iterable[str]) -> Iterable[str]:
    if isinstance(values, _CaseFoldSetOperations):
        return values._members
    return map(_fold, values)


def _folded(values: Iterable[str]) -> _FoldedMembers:
    if isinstance(values, _CaseFoldSetOperations):
        return values._members
    return set(map(_fold, values))


class _CaseFoldSetOperations(AbstractSet[str]):
    __slots__ = ()

    @property
    @abstractmethod
    def _members(self) -> _FoldedMembers: ...

    def _compare(
        self,
        other: object,
        relation: Callable[[_Comparable, _Comparable], bool],
        *,
        reverse: bool = False,
    ) -> bool:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        members = self._members
        if isinstance(other, _CaseFoldSetOperations):
            return relation(members, other._members)
        if type(other) is set or type(other) is frozenset:
            return relation(members, other)
        if not relation(len(members), len(other)):
            return False
        if reverse:
            return all(value in members for value in other)
        return all(value in other for value in members)

    def __eq__(self, other: object, /) -> bool:
        return self._compare(other, eq)

    def __le__(self, other: AbstractSet[object], /) -> bool:
        return self._compare(other, le)

    def __lt__(self, other: AbstractSet[object], /) -> bool:
        return self._compare(other, lt)

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        return self._compare(other, ge, reverse=True)

    def __gt__(self, other: AbstractSet[object], /) -> bool:
        return self._compare(other, gt, reverse=True)

    def isdisjoint(self, other: Iterable[object], /) -> bool:
        if isinstance(other, _CaseFoldSetOperations):
            return self._members.isdisjoint(other._members)
        return not any(value in self for value in other)


class _CaseFoldSet[S: set[str] | frozenset[str]](_CaseFoldSetOperations):
    _values: S

    @abstractmethod
    def _result(self, members: AbstractSet[str]) -> Self: ...

    @property
    def _members(self) -> _FoldedMembers:
        return self._values

    def __contains__(self, value: object, /) -> bool:
        return isinstance(value, str) and value.casefold() in self._values

    def __iter__(self, /) -> Iterator[str]:
        return iter(self._values)

    def __len__(self, /) -> int:
        return len(self._values)

    def __or__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._result(self._values.union(_iter_folded(cast(Iterable[str], other))))

    __ror__ = __or__

    def __and__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._result(self._values.intersection(_iter_folded(cast(Iterable[str], other))))

    __rand__ = __and__

    def __sub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._result(self._values.difference(_iter_folded(cast(Iterable[str], other))))

    def __rsub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._result(_folded(cast(Iterable[str], other)) - self._values)

    def __xor__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        return self._result(self._values ^ _folded(cast(Iterable[str], other)))

    __rxor__ = __xor__

    def union(self, *others: Iterable[str]) -> Self:
        return self._result(self._values.union(*map(_iter_folded, others)))

    def intersection(self, *others: Iterable[str]) -> Self:
        return self._result(self._values.intersection(*map(_iter_folded, others)))

    def difference(self, *others: Iterable[str]) -> Self:
        return self._result(self._values.difference(*map(_iter_folded, others)))

    def symmetric_difference(self, other: Iterable[str], /) -> Self:
        return self._result(self._values.symmetric_difference(_iter_folded(other)))

    def issubset(self, other: Iterable[str], /) -> bool:
        return self._values.issubset(_iter_folded(other))

    def issuperset(self, other: Iterable[str], /) -> bool:
        return self._values.issuperset(_iter_folded(other))


class FrozenCaseFoldSet(_CaseFoldSet[frozenset[str]]):
    """An immutable string set with Unicode case-folded membership checks."""

    def __init__(self, values: Iterable[str] = (), /) -> None:
        self._values = frozenset(_iter_folded(values))

    def _result(self, members: AbstractSet[str]) -> Self:
        cls = type(self)
        if cls is not FrozenCaseFoldSet:
            return cls(members)
        result = cls.__new__(cls)
        result._values = frozenset(members)
        return result

    def copy(self, /) -> Self:
        return self if type(self) is FrozenCaseFoldSet else type(self)(self)

    def __repr__(self) -> str:
        return f'{type(self).__name__}{repr(self._values).removeprefix("frozenset")}'


class CaseFoldSet(_CaseFoldSet[set[str]], MutableSet[str]):
    """A mutable string set with Unicode case-folded membership checks."""

    def __init__(self, values: Iterable[str] = (), /) -> None:
        self._values = set(_iter_folded(values))

    @classmethod
    def _from_members(cls, members: AbstractSet[str]) -> Self:
        if cls is not CaseFoldSet:
            return cls(members)
        result = cls.__new__(cls)
        result._values = members if type(members) is set else set(members)
        return result

    def _result(self, members: AbstractSet[str]) -> Self:
        return type(self)._from_members(members)

    def add(self, value: str, /) -> None:
        self._values.add(_fold(value))

    def discard(self, value: str, /) -> None:
        self._values.discard(_fold(value))

    def remove(self, value: str, /) -> None:
        self._values.remove(_fold(value))

    def pop(self, /) -> str:
        return self._values.pop()

    def clear(self, /) -> None:
        self._values.clear()

    def copy(self, /) -> Self:
        return self._result(self._values.copy())

    def update(self, *others: Iterable[str]) -> None:
        for other in others:
            self._values.update(_iter_folded(other))

    def intersection_update(self, *others: Iterable[str]) -> None:
        self._values.intersection_update(*map(_iter_folded, others))

    def difference_update(self, *others: Iterable[str]) -> None:
        for other in others:
            self._values.difference_update(_iter_folded(other))

    def symmetric_difference_update(self, other: Iterable[str], /) -> None:
        self._values.symmetric_difference_update(_iter_folded(other))

    def __ior__(self, other: AbstractSet[str], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.update(other)
        return self

    def __iand__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.intersection_update(cast(Iterable[str], other))
        return self

    def __isub__(self, other: AbstractSet[object], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.difference_update(cast(Iterable[str], other))
        return self

    def __ixor__(self, other: AbstractSet[str], /) -> Self:
        if not isinstance(other, AbstractSet):
            return NotImplemented
        self.symmetric_difference_update(other)
        return self

    def __repr__(self) -> str:
        values = repr(self._values) if self._values else ''
        return f'{type(self).__name__}({values})'


class CaseFoldDict[VT](MutableMapping[str, VT]):
    """A mapping whose keys support Unicode case-folded lookups."""

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        self._data: dict[str, VT] = {}
        self.update(other, **kwargs)

    def __contains__(self, key: object, /) -> bool:
        try:
            key = cast(_CaseFoldable[object], key).casefold()
        except AttributeError, TypeError:
            return False
        return key in self._data

    def __getitem__(self, key: str, /) -> VT:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        return self._data[key]

    def __eq__(self, other: object, /) -> bool:
        if type(self) is not CaseFoldDict:
            return super().__eq__(other)
        return _mapping_equal(self._data, other)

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

    def update(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        if isinstance(other, CaseFoldDict):
            self._data.update(other._data)  # noqa: SLF001
        elif type(other) is dict or type(other) is frozendict:
            for key, value in other.items():
                self[key] = value
        else:
            super().update(other)
        for key, value in kwargs.items():
            self[key] = value

    @overload
    def setdefault(self, key: str, default: None = None, /) -> VT | None: ...

    @overload
    def setdefault(self, key: str, default: VT, /) -> VT: ...

    def setdefault(self, key: str, default: VT | None = None) -> VT | None:
        if type(self) is not CaseFoldDict:
            return super().setdefault(key, cast(VT, default))
        return self._data.setdefault(_fold(key), cast(VT, default))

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

    def __reversed__(self) -> Iterator[str]:
        return reversed(self._data)

    def keys(self) -> KeysView[str]:
        return _CaseFoldKeys(self)

    def items(self) -> ItemsView[str, VT]:
        return _CaseFoldItems(self)

    def values(self) -> ValuesView[VT]:
        return self._data.values()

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

    @classmethod
    def fromkeys(cls, iterable: Iterable[str], value: VT = None, /) -> Self:
        return cls(zip(iterable, repeat(value)))

    def __len__(self, /) -> int:
        return len(self._data)

    def __iter__(self, /) -> Iterator[str]:
        return iter(self._data)

    @recursive_repr()
    def __repr__(self) -> str:
        return f'{type(self).__name__}({self._data!r})'


class FrozenCaseFoldDict[VT](Mapping[str, VT]):
    """An owned, read-only snapshot with Unicode case-folded key lookup."""

    def __init__(self, other: _UpdateSource[VT] = (), /, **kwargs: VT) -> None:
        normalized = CaseFoldDict(other, **kwargs)
        # Pyright 1.1.414 bundles a stale frozendict constructor stub.
        self._data = frozendict(normalized._data)  # noqa: SLF001  # pyright: ignore[reportCallIssue]

    def __getstate__(self) -> list[frozendict[str, VT]]:
        return [self._data]

    def __setstate__(self, state: list[frozendict[str, VT]], /) -> None:
        (self._data,) = state

    def __getitem__(self, key: str, /) -> VT:
        try:
            key = key.casefold()
        except AttributeError, TypeError:
            raise KeyError(key) from None
        return self._data[key]

    def __eq__(self, other: object, /) -> bool:
        if type(self) is not FrozenCaseFoldDict:
            return super().__eq__(other)
        return _mapping_equal(self._data, other)

    def __contains__(self, key: object, /) -> bool:
        if type(self) is not FrozenCaseFoldDict:
            return super().__contains__(key)
        try:
            key = cast(_CaseFoldable[object], key).casefold()
        except AttributeError, TypeError:
            return False
        return key in self._data

    @overload
    def get(self, key: str, /) -> VT | None: ...

    @overload
    def get(self, key: str, /, default: VT) -> VT: ...

    @overload
    def get[T](self, key: str, /, default: T) -> VT | T: ...

    def get[T](self, key: str, /, default: T = None) -> VT | T:
        if type(self) is not FrozenCaseFoldDict:
            return super().get(key, default)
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

    def keys(self) -> KeysView[str]:
        return _CaseFoldKeys(self)

    def items(self) -> ItemsView[str, VT]:
        return _CaseFoldItems(self)

    def values(self) -> ValuesView[VT]:
        return self._data.values()

    @recursive_repr()
    def __repr__(self) -> str:
        return f'{type(self).__name__}{repr(self._data).removeprefix("frozendict")}'


type _CaseFoldMapping[V] = CaseFoldDict[V] | FrozenCaseFoldDict[V]


def _mapping_equal(values: Mapping[str, object], other: object) -> bool:
    if type(other) is CaseFoldDict or type(other) is FrozenCaseFoldDict:
        return values == other._data  # noqa: SLF001
    if type(other) is dict or type(other) is frozendict:
        return values == other
    if isinstance(other, Mapping):
        return values == dict(other.items())
    return NotImplemented


class _CaseFoldKeysOperations(_CaseFoldSetOperations):
    __slots__ = ()

    def _result(self, members: AbstractSet[str]) -> CaseFoldSet:
        return CaseFoldSet._from_members(members)  # noqa: SLF001

    def __or__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        members = self._members
        values = _iter_folded(cast(Iterable[str], other))
        if isinstance(members, (set, frozenset)):
            return self._result(members.union(values))
        return self._result(members | values)

    __ror__ = __or__

    def __and__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        members = self._members
        values = _iter_folded(cast(Iterable[str], other))
        if isinstance(members, (set, frozenset)):
            return self._result(members.intersection(values))
        return self._result(members & values)

    __rand__ = __and__

    def __sub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        members = self._members
        values = _iter_folded(cast(Iterable[str], other))
        if isinstance(members, (set, frozenset)):
            return self._result(members.difference(values))
        return self._result(members - values)

    def __rsub__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(_folded(cast(Iterable[str], other)) - self._members)

    def __xor__(self, other: Iterable[object], /) -> CaseFoldSet:
        if not isinstance(other, Iterable):
            return NotImplemented
        return self._result(self._members ^ _folded(cast(Iterable[str], other)))

    __rxor__ = __xor__


class _CaseFoldKeys[V](_CaseFoldKeysOperations, KeysView[str]):
    __slots__ = ()
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)

    @property
    def _members(self) -> _FoldedMembers:
        mapping = self._mapping
        if type(mapping) is CaseFoldDict or type(mapping) is FrozenCaseFoldDict:
            return mapping._data.keys()  # noqa: SLF001
        return set(mapping)

    def __iter__(self) -> Iterator[str]:
        return iter(self._mapping)

    @property
    def mapping(self) -> MappingProxyType[str, V]:
        return MappingProxyType(self._mapping)

    def __reversed__(self) -> Iterator[str]:
        return reversed(self._mapping)


class _CaseFoldItems[V](ItemsView[str, V]):
    __slots__ = ()
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)

    @property
    def mapping(self) -> MappingProxyType[str, V]:
        return MappingProxyType(self._mapping)

    def _native_data(self) -> dict[str, V] | frozendict[str, V] | None:
        mapping = self._mapping
        if type(mapping) is CaseFoldDict or type(mapping) is FrozenCaseFoldDict:
            return mapping._data  # noqa: SLF001
        return None

    def __iter__(self) -> Iterator[tuple[str, V]]:
        data = self._native_data()
        if data is not None:
            return iter(data.items())
        return super().__iter__()

    def __reversed__(self) -> Iterator[tuple[str, V]]:
        data = self._native_data()
        if data is not None:
            return reversed(data.items())
        mapping = self._mapping
        return ((key, mapping[key]) for key in reversed(mapping))

    def __eq__(self, other: object, /) -> bool:
        if isinstance(other, _CaseFoldItems):
            data, other_data = self._native_data(), other._native_data()
            if data is not None and other_data is not None:
                return data.items() == other_data.items()
        return super().__eq__(other)

    def __le__(self, other: AbstractSet[object], /) -> bool:
        if isinstance(other, _CaseFoldItems):
            data, other_data = self._native_data(), other._native_data()
            if data is not None and other_data is not None:
                return data.items() <= other_data.items()
        return super().__le__(other)

    def __ge__(self, other: AbstractSet[object], /) -> bool:
        if isinstance(other, _CaseFoldItems):
            data, other_data = self._native_data(), other._native_data()
            if data is not None and other_data is not None:
                return data.items() >= other_data.items()
        return super().__ge__(other)

    def __or__[T](self, other: Iterable[T], /) -> set[tuple[str, V] | T]:
        if not isinstance(other, Iterable):
            return NotImplemented
        data = self._native_data()
        if data is not None:
            return data.items() | other
        return super().__or__(other)

    __ror__ = __or__
