from collections.abc import (
    ItemsView,
    Iterable,
    Iterator,
    KeysView,
    Mapping,
    MutableMapping,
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


class _CaseFoldable[T](Protocol):
    def casefold(self) -> T: ...


class FrozenCaseFoldSet(AbstractSet[str]):
    """An immutable string set with Unicode case-folded membership checks."""

    def __init__(self, values: Iterable[str] = (), /) -> None:
        self._values = frozenset(self._fold(value) for value in values)

    @staticmethod
    def _fold(value: str) -> str:
        try:
            return cast(_CaseFoldable[str], value).casefold()
        except AttributeError, TypeError:
            raise TypeError(f'{type(value).__name__!r} object is not case-foldable') from None

    def __contains__(self, value: object, /) -> bool:
        return isinstance(value, str) and value.casefold() in self._values

    def __iter__(self, /) -> Iterator[str]:
        return iter(self._values)

    def __len__(self, /) -> int:
        return len(self._values)

    def __repr__(self) -> str:
        return f'{type(self).__name__}{repr(self._values).removeprefix("frozenset")}'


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
        else:
            super().update(other)
        for key, value in kwargs.items():
            self[key] = value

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


class _CaseFoldKeys[V](KeysView[str]):
    __slots__ = ()
    _mapping: _CaseFoldMapping[V]

    def __init__(self, mapping: _CaseFoldMapping[V]) -> None:
        super().__init__(mapping)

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

    def __reversed__(self) -> Iterator[tuple[str, V]]:
        mapping = self._mapping
        return ((key, mapping[key]) for key in reversed(mapping))
