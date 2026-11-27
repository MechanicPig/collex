from types import MappingProxyType as MappingProxy

from ._containers import (
    CaseFoldDict as CaseFoldDict,
)
from ._containers import (
    FrozenCaseFoldDict as FrozenCaseFoldDict,
)
from ._containers import (
    FrozenCaseFoldSet as FrozenCaseFoldSet,
)
from ._containers import (
    KeyedDict as KeyedDict,
)
from ._containers import (
    KeyedOrderedDict as KeyedOrderedDict,
)
from ._identity import IdentityDict as IdentityDict
from ._identity import IdentitySet as IdentitySet
from ._ordered import OrderedDict as OrderedDict  # pyright: ignore[reportMissingModuleSource]
from ._proxy import SequenceProxy as SequenceProxy  # pyright: ignore[reportMissingModuleSource]
from ._proxy import SetProxy as SetProxy  # pyright: ignore[reportMissingModuleSource]

__all__ = [
    'CaseFoldDict',
    'FrozenCaseFoldDict',
    'FrozenCaseFoldSet',
    'IdentityDict',
    'IdentitySet',
    'KeyedDict',
    'KeyedOrderedDict',
    'MappingProxy',
    'OrderedDict',
    'SequenceProxy',
    'SetProxy',
]
