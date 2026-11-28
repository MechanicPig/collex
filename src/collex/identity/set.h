#ifndef COLLEX_IDENTITY_SET_H
#define COLLEX_IDENTITY_SET_H
#include <Python.h>

enum idset_operation {
    SET_UNION,
    SET_INTERSECTION,
    SET_DIFFERENCE,
    SET_SYMMETRIC_DIFFERENCE,
};

int idset_check(PyObject *);
PyObject *idset_iterable_binary(PyObject *, PyObject *, enum idset_operation);

#endif
