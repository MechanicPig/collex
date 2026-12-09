from collections.abc import (
    ItemsView as _ItemsView,
    KeysView as _KeysView,
    ValuesView as _ValuesView,
)

from ._ordered import (  # pyright: ignore[reportMissingModuleSource]
    OrderedDict as OrderedDict,
    odict_items as _odict_items,
    odict_keys as _odict_keys,
    odict_values as _odict_values,
)
from .casefold import (
    CaseFoldDict as CaseFoldDict,
    CaseFoldSet as CaseFoldSet,
    FrozenCaseFoldDict as FrozenCaseFoldDict,
    FrozenCaseFoldSet as FrozenCaseFoldSet,
)
from .identity import IdentityDict as IdentityDict, IdentitySet as IdentitySet
from .keyeddict import KeyedDict as KeyedDict, KeyedOrderedDict as KeyedOrderedDict
from .proxy import (
    MappingProxy as MappingProxy,
    SequenceProxy as SequenceProxy,
    SetProxy as SetProxy,
)

_KeysView.register(_odict_keys)
_ItemsView.register(_odict_items)
_ValuesView.register(_odict_values)
