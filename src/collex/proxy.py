from collections.abc import Collection, Sequence
from types import MappingProxyType as MappingProxy

from ._proxy import SequenceProxy, SetProxy  # pyright: ignore[reportMissingModuleSource]

__all__ = ['MappingProxy', 'SequenceProxy', 'SetProxy']

Sequence.register(SequenceProxy)  # pyright: ignore[reportAttributeAccessIssue]
Collection.register(SetProxy)  # pyright: ignore[reportAttributeAccessIssue]
