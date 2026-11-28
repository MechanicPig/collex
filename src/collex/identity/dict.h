#ifndef COLLEX_IDENTITY_DICT_H
#define COLLEX_IDENTITY_DICT_H
#include <Python.h>

/* Layouts from CPython 3.15.2's dictobject.h and pycore_dict.h.
   See LICENSE.cpython for the upstream license. */
typedef struct {
    Py_hash_t me_hash;
    PyObject *me_key;
    PyObject *me_value;
} IdentityEntry;

/* Only combined general-key tables are used by IdentityDict. */
typedef struct {
    PyObject *me_key;
    PyObject *me_value;
} IdentityUnicodeEntry;

typedef struct {
    Py_ssize_t dk_refcnt;
    uint8_t dk_log2_size;
    uint8_t dk_log2_index_bytes;
    uint8_t dk_kind;
#ifdef Py_GIL_DISABLED
    PyMutex dk_mutex;
#endif
    uint32_t dk_version;
    Py_ssize_t dk_usable;
    Py_ssize_t dk_nentries;
    char dk_indices[];  /* Entries follow the variable-width indices. */
} IdentityDictKeysObject;

typedef struct {
    uint8_t capacity;
    uint8_t size;
    uint8_t embedded;
    uint8_t valid;
    PyObject *values[1];
} IdentityDictValues;

typedef struct {
    PyObject_HEAD
    Py_ssize_t ma_used;
    uint64_t _ma_watcher_tag;  /* Used here as the structural mutation counter. */
    IdentityDictKeysObject *ma_keys;
    IdentityDictValues *ma_values;
} IdentityDictObject;

static inline size_t
identity_index_bytes(const IdentityDictKeysObject *keys)
{
    return (size_t)1 << keys->dk_log2_index_bytes;
}

static inline IdentityEntry *
identity_entries(IdentityDictKeysObject *keys)
{
    return (IdentityEntry *)(keys->dk_indices + identity_index_bytes(keys));
}

PyObject *identity_value_ref(IdentityDictObject *, PyObject *);
IdentityDictObject *identity_copy_exact(IdentityDictObject *);
int identity_remove(IdentityDictObject *, PyObject *);

enum identity_view_kind { IDENTITY_KEYS, IDENTITY_ITEMS, IDENTITY_VALUES };

PyObject *identity_view_new(IdentityDictObject *, enum identity_view_kind);
PyObject *identity_iter_new(IdentityDictObject *, enum identity_view_kind, int);
int identity_views_ready(PyObject *);

#endif
