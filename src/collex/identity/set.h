#ifndef COLLEX_IDENTITY_SET_H
#define COLLEX_IDENTITY_SET_H
#include <Python.h>

enum idset_operation {
    IDSET_OP_UNION,
    IDSET_OP_INTERSECTION,
    IDSET_OP_DIFFERENCE,
    IDSET_OP_SYMMETRIC_DIFFERENCE,
};

/* At least one operand is an IdentitySet or an IdentityDict keys view. */
PyObject *idset_or_keys_binary(PyObject *left, PyObject *right, enum idset_operation operation);
/* Both operands must use identity semantics for comparison. */
PyObject *idset_or_keys_richcompare(PyObject *left, PyObject *right, int op);
/* The receiver uses identity semantics. The other operand may be any iterable. */
PyObject *idset_or_keys_isdisjoint(PyObject *self, PyObject *other);
int idset_ready(PyObject *, PyObject *);

#endif
