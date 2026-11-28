from collections.abc import Collection as _Collection, Sequence as _Sequence
from types import MappingProxyType as _MappingProxyType

from ._proxy import (  # pyright: ignore[reportMissingModuleSource]
    SequenceProxy as SequenceProxy,
    SetProxy as SetProxy,
)

MappingProxy = _MappingProxyType

_Sequence.register(SequenceProxy)  # pyright: ignore[reportAttributeAccessIssue]
_Collection.register(SetProxy)  # pyright: ignore[reportAttributeAccessIssue]
