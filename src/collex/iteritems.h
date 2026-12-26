/* Tuple recycling follows CPython's dict item iterators. See LICENSE.cpython. */
#ifndef COLLEX_ITERITEMS_H
#define COLLEX_ITERITEMS_H

#define Py_BUILD_CORE
#include "internal/pycore_tuple.h"
#undef Py_BUILD_CORE

static inline PyObject *
itemsiter_pair_steal(PyObject *key, PyObject *value)
{
#if PY_MINOR_VERSION == 14
    PyObject *pair[] = {key, value};
    return _PyTuple_FromArraySteal(pair, 2);
#else
    return _PyTuple_FromPairSteal(key, value);
#endif
}

/* Consume key and value. The iterator owns cached, even between next() calls. */
static inline PyObject *
itemsiter_result(PyObject *cached, PyObject *key, PyObject *value)
{
    if (!_PyObject_IsUniquelyReferenced(cached)) {
        return itemsiter_pair_steal(key, value);
    }

    Py_INCREF(cached);
    PyObject *old_key = PyTuple_GET_ITEM(cached, 0);
    PyObject *old_value = PyTuple_GET_ITEM(cached, 1);
    PyTuple_SET_ITEM(cached, 0, key);
    PyTuple_SET_ITEM(cached, 1, value);
    /* Match _PyTuple_Recycle using the exported GC tracking entry point. */
    _PyTuple_RESET_HASH_CACHE(cached);
    if (!_PyObject_GC_IS_TRACKED(cached)) {
        PyObject_GC_Track(cached);
    }
    /* Finalizers can reenter next() or run GC. Both slots are now valid,
       and the reference for the caller prevents reuse by a nested next(). */
    Py_DECREF(old_key);
    Py_DECREF(old_value);
    return cached;
}

#endif
