#ifndef COLLEX_IDENTITY_DICT_H
#define COLLEX_IDENTITY_DICT_H
#include <Python.h>

/* Identity hashes can be recomputed from the key pointer. */
typedef struct {
    PyObject *me_key;
    PyObject *me_value;
} IdentityDictEntry;

typedef struct {
    uint8_t dk_log2_size;
    uint8_t dk_log2_index_bytes;
    Py_ssize_t dk_usable;
    Py_ssize_t dk_nentries;
    char dk_indices[];  /* Entries follow this pointer-aligned index area. */
} IdentityDictKeysObject;

typedef struct {
    PyObject_HEAD
    Py_ssize_t ma_used;
    uint64_t version;
    IdentityDictKeysObject *ma_keys;
} IdentityDictObject;

static inline size_t
iddict_index_bytes(const IdentityDictKeysObject *keys)
{
    return (size_t)1 << keys->dk_log2_index_bytes;
}

static inline IdentityDictEntry *
iddict_entries(IdentityDictKeysObject *keys)
{
    return (IdentityDictEntry *)(keys->dk_indices + iddict_index_bytes(keys));
}

/* Return a borrowed live entry. The keys table must stay valid during the scan. */
static inline const IdentityDictEntry *
iddict_next(IdentityDictKeysObject *keys, Py_ssize_t *pos)
{
    const IdentityDictEntry *entries = iddict_entries(keys);
    while (*pos < keys->dk_nentries) {
        const IdentityDictEntry *entry = &entries[(*pos)++];
        if (entry->me_key != NULL) {
            return entry;
        }
    }
    return NULL;
}

IdentityDictObject *iddict_copy_exact(IdentityDictObject *);
int iddict_contains_key(IdentityDictObject *, PyObject *);
PyObject *iddict_value_ref(IdentityDictObject *, PyObject *);
int iddict_discard(IdentityDictObject *, PyObject *);

enum iddict_view_kind { IDENTITY_KEYS, IDENTITY_ITEMS, IDENTITY_VALUES };

PyObject *iddict_view_new(IdentityDictObject *, enum iddict_view_kind);
PyObject *iddict_iter_new(IdentityDictObject *, enum iddict_view_kind, int);
int iddict_views_ready(PyObject *);
int iddict_keys_check(PyObject *);
IdentityDictObject *iddict_keys_mapping(PyObject *);

#endif
