from collections.abc import (
    ItemsView as _ItemsView,
    KeysView as _KeysView,
    MutableMapping as _MutableMapping,
    MutableSet as _MutableSet,
    ValuesView as _ValuesView,
)

from ._identity import (  # pyright: ignore[reportMissingImports]
    IdentityDict as IdentityDict,
    IdentitySet as IdentitySet,
    iddict_items as _iddict_items,
    iddict_keys as _iddict_keys,
    iddict_values as _iddict_values,
)

_MutableMapping.register(IdentityDict)  # pyright: ignore[reportAttributeAccessIssue]
_MutableSet.register(IdentitySet)  # pyright: ignore[reportAttributeAccessIssue]
_KeysView.register(_iddict_keys)
_ItemsView.register(_iddict_items)
_ValuesView.register(_iddict_values)
