#ifndef COLLEX_IDENTITY_SET_H
#define COLLEX_IDENTITY_SET_H
#include <Python.h>

/* Internally, set-like means IdentitySet or IdentityDict keys view.
   These operations require at least one set-like operand, accept an iterable
   on the other side, and return a new IdentitySet. */
PyObject *idsetlike_union(PyObject *left, PyObject *right);
PyObject *idsetlike_intersection(PyObject *left, PyObject *right);
PyObject *idsetlike_difference(PyObject *left, PyObject *right);
PyObject *idsetlike_symmetric_difference(PyObject *left, PyObject *right);
/* Both operands must use identity semantics for comparison. */
PyObject *idsetlike_richcompare(PyObject *left, PyObject *right, int op);
/* The receiver uses identity semantics. The other operand may be any iterable. */
PyObject *idsetlike_isdisjoint(PyObject *self, PyObject *other);
int idset_ready(PyObject *, PyObject *);

#endif
