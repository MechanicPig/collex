import sys

if sys.version_info >= (3, 15):
    from builtins import frozendict, sentinel

    type AnyDict[KT, VT] = dict[KT, VT] | frozendict[KT, VT]
    DICT_TYPES = (dict, frozendict)

    _MISSING = sentinel('_MISSING')
    type Missing = _MISSING
else:
    from enum import Enum

    type AnyDict[KT, VT] = dict[KT, VT]
    DICT_TYPES = (dict,)

    class Missing(Enum):
        TOKEN = 0

    _MISSING = Missing.TOKEN
