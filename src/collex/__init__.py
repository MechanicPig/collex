import sys as _sys

from ._ordered import OrderedDict as OrderedDict  # pyright: ignore[reportMissingModuleSource]
from .casefold import (
    CaseFoldDict as CaseFoldDict,
    CaseFoldMapping as CaseFoldMapping,
    CaseFoldSet as CaseFoldSet,
    FrozenCaseFoldSet as FrozenCaseFoldSet,
)
from .identity import IdentityDict as IdentityDict, IdentitySet as IdentitySet
from .keyeddict import KeyedDict as KeyedDict, KeyedOrderedDict as KeyedOrderedDict
from .proxy import (
    MappingProxy as MappingProxy,
    SequenceProxy as SequenceProxy,
    SetProxy as SetProxy,
)

if _sys.version_info >= (3, 15):
    from .casefold import FrozenCaseFoldDict as FrozenCaseFoldDict
