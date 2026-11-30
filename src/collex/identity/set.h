#ifndef COLLEX_IDENTITY_SET_H
#define COLLEX_IDENTITY_SET_H
#include <Python.h>

enum idset_operation {
    IDSET_OP_UNION,
    IDSET_OP_INTERSECTION,
    IDSET_OP_DIFFERENCE,
    IDSET_OP_SYMMETRIC_DIFFERENCE,
};

PyObject *idset_iterable_binary(PyObject *, PyObject *, enum idset_operation);
PyObject *idset_richcompare(PyObject *, PyObject *, int);
PyObject *idset_isdisjoint(PyObject *, PyObject *);
int idset_ready(PyObject *, PyObject *);

#endif
