from collections.abc import Callable, ItemsView, Iterable, Iterator, KeysView, Mapping, ValuesView
from reprlib import recursive_repr
from typing import Any, Self, cast, overload

from ._ordered import OrderedDict  # pyright: ignore[reportMissingModuleSource]
from .proxy import MappingProxy

_MISSING = sentinel('_MISSING')


class KeyedDict[KT, VT](Mapping[KT, VT]):
    """Ordered mapping whose keys are derived from values by a fixed instance rule.

    Adding overwrites an existing value without changing its position.
    Values must retain the same derived key while stored.
    """

    _key: Callable[[VT], KT]

    @overload
    def __new__(cls, other: KeyedDict[Any, VT], *, key: Callable[[VT], KT]) -> Self: ...

    @overload
    def __new__(cls, other: Iterable[VT] = (), *, key: Callable[[VT], KT]) -> Self: ...

    def __new__(
        cls, other: Iterable[VT] | KeyedDict[Any, VT] = (), *, key: Callable[[VT], KT]
    ) -> Self:
        self = super().__new__(cls)
        self._key = key
        self._init_data()
        return self

    @overload
    def __init__(self, other: KeyedDict[Any, VT], *, key: Callable[[VT], KT]) -> None: ...

    @overload
    def __init__(self, other: Iterable[VT] = (), *, key: Callable[[VT], KT]) -> None: ...

    def __init__(
        self, other: Iterable[VT] | KeyedDict[Any, VT] = (), *, key: Callable[[VT], KT]
    ) -> None:
        self.update(other)

    def _init_data(self) -> None:
        data: dict[KT, VT] = {}
        self._data = data

    @property
    def key(self) -> Callable[[VT], KT]:
        return self._key

    @property
    def mapping(self) -> MappingProxy[KT, VT]:
        """A live, read-only view of the mapping with derived keys."""
        return MappingProxy(self._data)

    def __len__(self) -> int:
        return len(self._data)

    def __contains__(self, key: object, /) -> bool:
        return key in self._data

    def __iter__(self) -> Iterator[KT]:
        return iter(self._data)

    def __reversed__(self) -> Iterator[KT]:
        return reversed(self._data)

    def keys(self) -> KeysView[KT]:
        return self._data.keys()

    def values(self) -> ValuesView[VT]:
        return self._data.values()

    def items(self) -> ItemsView[KT, VT]:
        return self._data.items()

    def __getitem__(self, key: KT, /) -> VT:
        return self._data[key]

    @overload
    def get(self, key: KT, /) -> VT | None: ...

    @overload
    def get(self, key: KT, /, default: VT) -> VT: ...

    @overload
    def get[T](self, key: KT, /, default: T) -> VT | T: ...

    def get[T](self, key: KT, /, default: T = None) -> VT | T:
        return self._data.get(key, default)

    def __eq__(self, other: object, /) -> bool:
        if isinstance(other, KeyedDict):
            # Compare native storage without allocating temporary mappings.
            return self._data == other._data
        if isinstance(other, dict) or type(other) is frozendict:
            return self._data == other
        if isinstance(other, Mapping):
            return self._data == dict(other.items())
        return NotImplemented

    def __delitem__(self, key: KT, /) -> None:
        del self._data[key]

    def add(self, value: VT, /) -> None:
        self._data[self._key(value)] = value

    def adddefault(self, value: VT, /) -> VT:
        return self._data.setdefault(self._key(value), value)

    def update(self, other: Iterable[VT] | KeyedDict[Any, VT]) -> None:
        if other is self:
            return
        if isinstance(other, KeyedDict):
            # Mapping also satisfies Iterable (of keys); treat maps as value inputs.
            mapped = cast(KeyedDict[Any, VT], other)
            if not mapped:
                return
            # Bulk copying must not bypass a subclass's public insertion constraints.
            if mapped.key is self._key and type(self).add is KeyedDict.add:
                # An identical projection lets both storage types reuse existing keys.
                compatible = cast(KeyedDict[KT, VT], mapped)
                self._data.update(compatible._data)  # noqa: SLF001
                return
            values = mapped.values()
        else:
            values = other
        for value in values:
            self.add(value)

    def replace(self, value: VT, /) -> None:
        key = self._key(value)
        if key not in self._data:
            raise KeyError(key)
        self._data[key] = value

    @overload
    def pop(self, key: KT, /) -> VT: ...

    @overload
    def pop[T](self, key: KT, /, default: T) -> VT | T: ...

    def pop[T](self, key: KT, /, default: T | _MISSING = _MISSING) -> VT | T:
        if default is _MISSING:
            return self._data.pop(key)
        return self._data.pop(key, default)

    def popitem(self) -> tuple[KT, VT]:
        return self._data.popitem()

    def clear(self) -> None:
        self._data.clear()

    def copy(self) -> Self:
        return self.__copy__()

    def __copy__(self) -> Self:
        return type(self)(self, key=self._key)

    def __getnewargs_ex__(self) -> tuple[tuple[()], dict[str, Callable[[VT], KT]]]:
        return (), {'key': self._key}

    @recursive_repr()
    def __repr__(self) -> str:
        return f'{type(self).__name__}({list(self._data.values())!r}, key={self._key!r})'


class KeyedOrderedDict[KT, VT](KeyedDict[KT, VT]):
    """Derived-key mapping with order-sensitive equality against ordered mappings."""

    def _init_data(self) -> None:
        data: OrderedDict[KT, VT] = OrderedDict()
        self._data = data

    def popitem(self, last: bool = True) -> tuple[KT, VT]:
        return self._data.popitem(last)

    def move_to_end(self, key: KT, /, last: bool = True) -> None:
        self._data.move_to_end(key, last)

    def insert_before(self, anchor: KT, value: VT, /) -> None:
        self._data.insert_before(anchor, self.key(value), value)

    def insert_after(self, anchor: KT, value: VT, /) -> None:
        self._data.insert_after(anchor, self.key(value), value)

    def move_before(self, key: KT, anchor: KT, /) -> None:
        self._data.move_before(key, anchor)

    def move_after(self, key: KT, anchor: KT, /) -> None:
        self._data.move_after(key, anchor)

    @overload
    def peek_before(self, anchor: KT, /) -> KT: ...
    @overload
    def peek_before[T](self, anchor: KT, default: T, /) -> KT | T: ...

    def peek_before[T](self, anchor: KT, default: T | _MISSING = _MISSING, /) -> KT | T:
        if default is _MISSING:
            return self._data.peek_before(anchor)
        return self._data.peek_before(anchor, default)

    @overload
    def peek_after(self, anchor: KT, /) -> KT: ...
    @overload
    def peek_after[T](self, anchor: KT, default: T, /) -> KT | T: ...

    def peek_after[T](self, anchor: KT, default: T | _MISSING = _MISSING, /) -> KT | T:
        if default is _MISSING:
            return self._data.peek_after(anchor)
        return self._data.peek_after(anchor, default)

    def swap(self, first: KT, second: KT, /) -> None:
        self._data.swap(first, second)
