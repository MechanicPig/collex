/* CPython APIs shared by the ordered and identity extensions. */
#ifndef COLLEX_COMPAT_H
#define COLLEX_COMPAT_H

#include <Python.h>

#if PY_MAJOR_VERSION != 3 || (PY_MINOR_VERSION != 14 && PY_MINOR_VERSION != 15)
#  error "collex requires CPython 3.14 or 3.15"
#endif

#if PY_MINOR_VERSION == 14
#  define Py_BUILD_CORE
#  include "internal/pycore_modsupport.h"
#  undef Py_BUILD_CORE

#  define collex_anydict_check PyDict_Check
#  define collex_anydict_check_exact PyDict_CheckExact
#  define collex_parse_args _PyArg_ParseStack
#  define collex_parse_keywords _PyArg_ParseStackAndKeywords
#else
#  define collex_anydict_check PyAnyDict_Check
#  define collex_anydict_check_exact PyAnyDict_CheckExact
#  define collex_parse_args PyArg_ParseArray
#  define collex_parse_keywords(args, nargs, kwnames, parser, ...) \
    PyArg_ParseArrayAndKeywords(args, nargs, kwnames, (parser)->format, \
                                (parser)->keywords, __VA_ARGS__)
#endif

#endif
