#ifndef COLLEX_IDENTITY_H
#define COLLEX_IDENTITY_H
#include <Python.h>

typedef struct {
    PyObject *key;
    PyObject *value;
} IdentityEntry;

typedef struct {
    PyObject_HEAD
    Py_ssize_t *indices;
    IdentityEntry *entries;
    Py_ssize_t capacity;
    Py_ssize_t used;
    Py_ssize_t nentries;
    Py_ssize_t filled;  /* Active slots plus deletion markers. */
    size_t version;
} IdentityTableObject;

void identity_table_dealloc(IdentityTableObject *);
int identity_table_clear(IdentityTableObject *);
int identity_table_traverse(IdentityTableObject *, visitproc, void *);
int identity_table_contains(PyObject *, PyObject *);
int identity_table_add(IdentityTableObject *, PyObject *);
int identity_table_discard(IdentityTableObject *, PyObject *);
PyObject *identity_table_pop_key(IdentityTableObject *);
int identity_table_copy(IdentityTableObject *, IdentityTableObject *);
PyObject *identity_table_sizeof(PyObject *, PyObject *);
int identity_set_ready(PyObject *, PyObject *);

PyObject *identity_value_ref(IdentityTableObject *, PyObject *);
IdentityTableObject *identity_copy_exact(IdentityTableObject *);
int identity_remove(IdentityTableObject *, PyObject *);

enum identity_view_kind { IDENTITY_KEYS, IDENTITY_ITEMS, IDENTITY_VALUES };

PyObject *identity_view_new(IdentityTableObject *, enum identity_view_kind);
PyObject *identity_iter_new(IdentityTableObject *, enum identity_view_kind, int);
int identity_views_ready(PyObject *);

#endif
