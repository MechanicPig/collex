from collections.abc import Sequence as _Sequence, Set as _Set
from types import MappingProxyType as _MappingProxyType

from ._proxy import (  # pyright: ignore[reportMissingModuleSource]
    SequenceProxy as SequenceProxy,
    SetProxy as SetProxy,
)

MappingProxy = _MappingProxyType

_Sequence.register(SequenceProxy)  # pyright: ignore[reportAttributeAccessIssue]
_Set.register(SetProxy)  # pyright: ignore[reportAttributeAccessIssue]
