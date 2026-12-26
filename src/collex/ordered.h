/* Private dict access for the CPython OrderedDict port.
 * The index reader and perturbation probe follow Objects/dictobject.c.
 * Copyright and license notices are in LICENSE.cpython.
 */
#ifndef COLLEX_ORDERED_H
#define COLLEX_ORDERED_H

#include "compat.h"

/* Python.h was included as an extension. Enable internal declarations only
   while including the dict layouts and operations used by this adapter. */
#define Py_BUILD_CORE
#include "internal/pycore_dict.h"
#undef Py_BUILD_CORE

static inline void
odict_dict_notify_deleted(PyDictObject *dict, PyObject *key)
{
#if PY_MINOR_VERSION == 14
    _PyDict_NotifyEvent(PyInterpreterState_Get(), PyDict_EVENT_DELETED, dict, key, NULL);
#else
    _PyDict_NotifyEvent(PyDict_EVENT_DELETED, dict, key, NULL);
#endif
}

/* Only 3.15 exports the lock-held deletion entry point. */
#if PY_MINOR_VERSION == 14
#  define odict_dict_delitem_known_hash _PyDict_DelItem_KnownHash
#else
#  define odict_dict_delitem_known_hash _PyDict_DelItem_KnownHash_LockHeld
#endif

static inline Py_ssize_t
odict_dict_index_at(const PyDictKeysObject *keys, size_t slot)
{
    switch (keys->dk_log2_index_bytes - keys->dk_log2_size) {
        case 0: return ((const int8_t *)keys->dk_indices)[slot];
        case 1: return ((const int16_t *)keys->dk_indices)[slot];
#if SIZEOF_VOID_P > 4
        case 3: return ((const int64_t *)keys->dk_indices)[slot];
#endif
        default: return ((const int32_t *)keys->dk_indices)[slot];
    }
}

static inline size_t
odict_dict_next_slot(size_t slot, size_t *perturb, size_t mask)
{
    *perturb >>= 5;
    return (slot * 5 + *perturb + 1) & mask;
}

/* Find a canonical node key by identity, without hashing or comparing Python
   objects. The key has the stored hash and the caller holds the dictionary's critical section. */
static Py_ssize_t
odict_dict_find_entry_at(PyDictKeysObject *keys, PyObject *key, Py_hash_t hash,
                        size_t *slot_out)
{
    size_t perturb = (size_t)hash;
    size_t mask = (size_t)DK_SIZE(keys) - 1;
    size_t slot = perturb & mask;
    PyDictKeyEntry *entries = NULL;
    PyDictUnicodeEntry *unicode_entries = NULL;
    if (DK_IS_UNICODE(keys)) {
        unicode_entries = DK_UNICODE_ENTRIES(keys);
    }
    else {
        entries = DK_ENTRIES(keys);
    }
    for (;;) {
        Py_ssize_t index = odict_dict_index_at(keys, slot);
        if (index == DKIX_EMPTY) {
            return DKIX_EMPTY;
        }
        if (index >= 0) {
            PyObject *stored = entries != NULL ?
                               entries[index].me_key : unicode_entries[index].me_key;
            if (stored == key) {
                if (slot_out != NULL) {
                    *slot_out = slot;
                }
                return index;
            }
        }
        slot = odict_dict_next_slot(slot, &perturb, mask);
    }
}

static Py_ssize_t
odict_dict_find_entry(PyDictKeysObject *keys, PyObject *key, Py_hash_t hash)
{
    return odict_dict_find_entry_at(keys, key, hash, NULL);
}

/* Remove a live canonical entry from a combined table. The caller retains
   both objects across the deletion and notifies watchers after updating order. */
#ifdef Py_GIL_DISABLED
#  define ODICT_STORE_INDEX(index, bits) _Py_atomic_store_int##bits##_relaxed(&(index), DKIX_DUMMY)
#else
#  define ODICT_STORE_INDEX(index, bits) ((index) = DKIX_DUMMY)
#endif

static void
odict_dict_remove_slot(PyDictObject *dict, size_t slot, Py_ssize_t index)
{
    PyDictKeysObject *keys = dict->ma_keys;
    assert(dict->ma_values == NULL);
    assert(odict_dict_index_at(keys, slot) == index);
    FT_ATOMIC_STORE_SSIZE_RELAXED(dict->ma_used, dict->ma_used - 1);
    FT_ATOMIC_STORE_UINT32_RELAXED(keys->dk_version, 0);
    switch (keys->dk_log2_index_bytes - keys->dk_log2_size) {
        case 0: ODICT_STORE_INDEX(((int8_t *)keys->dk_indices)[slot], 8); break;
        case 1: ODICT_STORE_INDEX(((int16_t *)keys->dk_indices)[slot], 16); break;
#if SIZEOF_VOID_P > 4
        case 3: ODICT_STORE_INDEX(((int64_t *)keys->dk_indices)[slot], 64); break;
#endif
        default: ODICT_STORE_INDEX(((int32_t *)keys->dk_indices)[slot], 32); break;
    }
    if (DK_IS_UNICODE(keys)) {
        PyDictUnicodeEntry *entry = &DK_UNICODE_ENTRIES(keys)[index];
        PyObject *key = entry->me_key;
        PyObject *value = entry->me_value;
        FT_ATOMIC_STORE_PTR_RELEASE(entry->me_key, NULL);
        FT_ATOMIC_STORE_PTR_RELEASE(entry->me_value, NULL);
        Py_DECREF(key);
        Py_DECREF(value);
    }
    else {
        PyDictKeyEntry *entry = &DK_ENTRIES(keys)[index];
        PyObject *key = entry->me_key;
        PyObject *value = entry->me_value;
        FT_ATOMIC_STORE_PTR_RELEASE(entry->me_key, NULL);
        FT_ATOMIC_STORE_PTR_RELEASE(entry->me_value, NULL);
        Py_DECREF(key);
        Py_DECREF(value);
        FT_ATOMIC_STORE_SSIZE_RELAXED(entry->me_hash, 0);
    }
}

#endif
