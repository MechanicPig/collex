#ifndef COLLEX_IDENTITY_SET_H
#define COLLEX_IDENTITY_SET_H
#include <Python.h>

enum idset_operation {
    SET_UNION,
    SET_INTERSECTION,
    SET_DIFFERENCE,
    SET_SYMMETRIC_DIFFERENCE,
};

PyObject *idset_iterable_binary(PyObject *, PyObject *, enum idset_operation);
PyObject *idset_compare(PyObject *, PyObject *, int);
PyObject *idset_isdisjoint(PyObject *, PyObject *);

#endif
