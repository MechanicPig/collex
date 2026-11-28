#ifndef COLLEX_IDENTITY_DICT_H
#define COLLEX_IDENTITY_DICT_H
#include <Python.h>

typedef struct {
    PyObject *key;
    PyObject *value;
} IdentityEntry;

typedef struct {
    PyDictObject base;  /* The identity table uses its own indexes and entries. */
    Py_ssize_t *indices;
    IdentityEntry *entries;
    Py_ssize_t capacity;
    Py_ssize_t nentries;
    Py_ssize_t filled;  /* Active slots plus deletion markers. */
    size_t version;
} IdentityDictObject;

PyObject *identity_value_ref(IdentityDictObject *, PyObject *);
IdentityDictObject *identity_copy_exact(IdentityDictObject *);
int identity_remove(IdentityDictObject *, PyObject *);

enum identity_view_kind { IDENTITY_KEYS, IDENTITY_ITEMS, IDENTITY_VALUES };

PyObject *identity_view_new(IdentityDictObject *, enum identity_view_kind);
PyObject *identity_iter_new(IdentityDictObject *, enum identity_view_kind, int);
int identity_views_ready(PyObject *);

#endif
