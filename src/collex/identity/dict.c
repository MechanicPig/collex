#include "dict.h"
#include "set.h"
#include <stddef.h>
#include <string.h>

static PyTypeObject IdentityDictType;

#define INDEX_EMPTY (-1)
#define INDEX_DUMMY (-2)
#define MIN_CAPACITY 8

static Py_ssize_t
iddict_table_capacity(const IdentityDictKeysObject *keys)
{
    return (Py_ssize_t)1 << keys->dk_log2_size;
}

static Py_ssize_t
iddict_usable_entries(Py_ssize_t capacity)
{
    return capacity - capacity / 3 - 1;
}

static Py_ssize_t
iddict_get_index(const IdentityDictKeysObject *keys, size_t slot)
{
    switch (keys->dk_log2_index_bytes - keys->dk_log2_size) {
        case 0: {
            int8_t index;
            memcpy(&index, keys->dk_indices + slot, sizeof(index));
            return index;
        }
        case 1: {
            int16_t index;
            memcpy(&index, keys->dk_indices + slot * sizeof(index), sizeof(index));
            return index;
        }
        case 2: {
            int32_t index;
            memcpy(&index, keys->dk_indices + slot * sizeof(index), sizeof(index));
            return index;
        }
        default: {
            int64_t index;
            memcpy(&index, keys->dk_indices + slot * sizeof(index), sizeof(index));
            return (Py_ssize_t)index;
        }
    }
}

static void
iddict_set_index(IdentityDictKeysObject *keys, size_t slot, Py_ssize_t index)
{
    switch (keys->dk_log2_index_bytes - keys->dk_log2_size) {
        case 0: {
            int8_t value = (int8_t)index;
            memcpy(keys->dk_indices + slot, &value, sizeof(value));
            break;
        }
        case 1: {
            int16_t value = (int16_t)index;
            memcpy(keys->dk_indices + slot * sizeof(value), &value, sizeof(value));
            break;
        }
        case 2: {
            int32_t value = (int32_t)index;
            memcpy(keys->dk_indices + slot * sizeof(value), &value, sizeof(value));
            break;
        }
        default: {
            int64_t value = index;
            memcpy(keys->dk_indices + slot * sizeof(value), &value, sizeof(value));
            break;
        }
    }
}

/* Return the entry index or INDEX_EMPTY, and write the matching or insertion slot. */
static inline Py_ssize_t
iddict_lookup_slot(IdentityDictKeysObject *keys, PyObject *key, Py_hash_t hash,
                   Py_ssize_t *slot_out)
{
    IdentityDictEntry *entries = iddict_entries(keys);
    size_t mask = (size_t)iddict_table_capacity(keys) - 1;
    size_t perturb = (size_t)hash;
    size_t slot = perturb & mask;
    Py_ssize_t dummy = INDEX_EMPTY;

    for (;;) {
        Py_ssize_t index = iddict_get_index(keys, slot);
        if (index == INDEX_EMPTY) {
            *slot_out = dummy == INDEX_EMPTY ? (Py_ssize_t)slot : dummy;
            return INDEX_EMPTY;
        }
        if (index == INDEX_DUMMY) {
            if (dummy == INDEX_EMPTY) {
                dummy = (Py_ssize_t)slot;
            }
        }
        else if (entries[index].me_key == key) {
            *slot_out = (Py_ssize_t)slot;
            return index;
        }
        perturb >>= 5;
        slot = (slot * 5 + perturb + 1) & mask;
    }
}

/* The key is absent and the rebuilt index has no dummy slots. */
static inline Py_ssize_t
iddict_find_empty_slot(IdentityDictKeysObject *keys, Py_hash_t hash)
{
    size_t mask = (size_t)iddict_table_capacity(keys) - 1;
    size_t perturb = (size_t)hash;
    size_t slot = perturb & mask;
    while (iddict_get_index(keys, slot) != INDEX_EMPTY) {
        perturb >>= 5;
        slot = (slot * 5 + perturb + 1) & mask;
    }
    return (Py_ssize_t)slot;
}

static void
iddict_append_entry(IdentityDictObject *self, Py_ssize_t slot, IdentityDictEntry entry)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    iddict_set_index(keys, (size_t)slot, keys->dk_nentries);
    iddict_entries(keys)[keys->dk_nentries++] = entry;
    --keys->dk_usable;
    ++self->ma_used;
}

static size_t
iddict_table_size(size_t index_bytes, Py_ssize_t capacity)
{
    return offsetof(IdentityDictKeysObject, dk_indices) + index_bytes +
           (size_t)iddict_usable_entries(capacity) * sizeof(IdentityDictEntry);
}

static int
iddict_table_alloc(IdentityDictObject *self, Py_ssize_t capacity)
{
    if ((size_t)capacity > PY_SSIZE_T_MAX / (sizeof(IdentityDictEntry) + sizeof(int64_t))) {
        PyErr_NoMemory();
        return -1;
    }
    uint8_t log2_size = 0;
    for (Py_ssize_t remaining = capacity; remaining > 1; remaining >>= 1) {
        ++log2_size;
    }
    /* Match the signed index widths used by CPython's general-key tables. */
    uint8_t log2_index_bytes = log2_size;
    if (log2_size >= 32) {
        log2_index_bytes += 3;
    }
    else if (log2_size >= 16) {
        log2_index_bytes += 2;
    }
    else if (log2_size >= 8) {
        ++log2_index_bytes;
    }
    size_t index_bytes = (size_t)1 << log2_index_bytes;
    IdentityDictKeysObject *keys = PyMem_Malloc(iddict_table_size(index_bytes, capacity));
    if (keys == NULL) {
        PyErr_NoMemory();
        return -1;
    }
    *keys = (IdentityDictKeysObject){
        .dk_log2_size = log2_size,
        .dk_log2_index_bytes = log2_index_bytes,
        .dk_usable = iddict_usable_entries(capacity),
    };
    memset(keys->dk_indices, INDEX_EMPTY, index_bytes);
    self->ma_keys = keys;
    self->ma_used = 0;
    return 0;
}

static int
iddict_table_resize(IdentityDictObject *self)
{
    IdentityDictKeysObject *old = self->ma_keys;
    Py_ssize_t capacity = MIN_CAPACITY;
    if (old != NULL) {
        capacity = iddict_table_capacity(old);
        if (self->ma_used >= iddict_usable_entries(capacity) / 2) {
            if (capacity > PY_SSIZE_T_MAX / 2) {
                PyErr_NoMemory();
                return -1;
            }
            capacity *= 2;
        }
    }
    if (iddict_table_alloc(self, capacity) < 0) {
        return -1;
    }
    if (old != NULL) {
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(old, &pos)) != NULL) {
            Py_ssize_t slot = iddict_find_empty_slot(self->ma_keys, Py_HashPointer(entry->me_key));
            iddict_append_entry(self, slot, *entry);
        }
        PyMem_Free(old);
    }
    return 0;
}

static int
iddict_traverse(IdentityDictObject *self, visitproc visit, void *arg)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    if (keys != NULL) {
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(keys, &pos)) != NULL) {
            Py_VISIT(entry->me_key);
            Py_VISIT(entry->me_value);
        }
    }
    return 0;
}

static int
iddict_clear_internal(IdentityDictObject *self)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    if (keys == NULL) {
        return 0;
    }
    self->ma_keys = NULL;
    if (self->ma_used != 0) {
        self->ma_used = 0;
        ++self->version;
    }

    /* Finalizers see the empty table and may safely insert new entries. */
    IdentityDictEntry *entries = iddict_entries(keys);
    for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
        Py_XDECREF(entries[i].me_key);
        Py_XDECREF(entries[i].me_value);
    }
    PyMem_Free(keys);
    return 0;
}

static void
iddict_dealloc(IdentityDictObject *self)
{
    PyObject_GC_UnTrack(self);
    iddict_clear_internal(self);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *
iddict_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    return type->tp_alloc(type, 0);
}

static void
iddict_key_error(PyObject *key)
{
    PyObject *args = PyTuple_Pack(1, key);
    if (args != NULL) {
        PyErr_SetObject(PyExc_KeyError, args);
        Py_DECREF(args);
    }
}

static IdentityDictEntry *
iddict_lookup_entry(IdentityDictObject *self, PyObject *key)
{
    if (self->ma_used == 0) {
        return NULL;
    }
    Py_ssize_t slot;
    Py_ssize_t index = iddict_lookup_slot(self->ma_keys, key, Py_HashPointer(key), &slot);
    return index < 0 ? NULL : &iddict_entries(self->ma_keys)[index];
}

PyObject *
iddict_value_ref(IdentityDictObject *self, PyObject *key)
{
    IdentityDictEntry *entry = self == NULL ? NULL : iddict_lookup_entry(self, key);
    return entry == NULL ? NULL : Py_NewRef(entry->me_value);
}

static PyObject *
iddict_subscript(PyObject *op, PyObject *key)
{
    PyObject *value = iddict_value_ref((IdentityDictObject *)op, key);
    if (value == NULL) {
        iddict_key_error(key);
    }
    return value;
}

static PyObject *
iddict_pop_at(IdentityDictObject *self, Py_ssize_t slot, Py_ssize_t index)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    IdentityDictEntry *entries = iddict_entries(keys);
    IdentityDictEntry *entry = &entries[index];
    IdentityDictEntry old = *entry;
    *entry = (IdentityDictEntry){0};
    iddict_set_index(keys, (size_t)slot, INDEX_DUMMY);
    --self->ma_used;
    while (keys->dk_nentries > 0 && entries[keys->dk_nentries - 1].me_key == NULL) {
        --keys->dk_nentries;
    }
    ++self->version;
    Py_DECREF(old.me_key);
    return old.me_value;
}

static int
iddict_discard_key(IdentityDictObject *self, PyObject *key)
{
    if (self->ma_used != 0) {
        Py_ssize_t slot;
        Py_ssize_t index = iddict_lookup_slot(self->ma_keys, key, Py_HashPointer(key), &slot);
        if (index >= 0) {
            Py_DECREF(iddict_pop_at(self, slot, index));
            return 1;
        }
    }
    return 0;
}

static int
iddict_remove(IdentityDictObject *self, PyObject *key)
{
    if (iddict_discard_key(self, key)) {
        return 0;
    }
    iddict_key_error(key);
    return -1;
}

static int
iddict_insert_missing(IdentityDictObject *self, PyObject *key, PyObject *value,
                      Py_hash_t hash, Py_ssize_t slot)
{
    if (self->ma_keys == NULL || self->ma_keys->dk_usable == 0) {
        if (iddict_table_resize(self) < 0) {
            return -1;
        }
        slot = iddict_find_empty_slot(self->ma_keys, hash);
    }
    iddict_append_entry(self, slot, (IdentityDictEntry){Py_NewRef(key), Py_NewRef(value)});
    ++self->version;
    return 0;
}

static int
iddict_setitem(IdentityDictObject *self, PyObject *key, PyObject *value)
{
    Py_hash_t hash = Py_HashPointer(key);
    Py_ssize_t slot = INDEX_EMPTY;
    if (self->ma_keys != NULL) {
        Py_ssize_t index = iddict_lookup_slot(self->ma_keys, key, hash, &slot);
        if (index >= 0) {
            IdentityDictEntry *entry = &iddict_entries(self->ma_keys)[index];
            PyObject *old = entry->me_value;
            if (old != value) {
                entry->me_value = Py_NewRef(value);
                Py_DECREF(old);
            }
            return 0;
        }
    }
    return iddict_insert_missing(self, key, value, hash, slot);
}

static int
iddict_ass_subscript(PyObject *op, PyObject *key, PyObject *value)
{
    IdentityDictObject *self = (IdentityDictObject *)op;
    return value == NULL ? iddict_remove(self, key) : iddict_setitem(self, key, value);
}

static Py_ssize_t
iddict_length(PyObject *op)
{
    return ((IdentityDictObject *)op)->ma_used;
}

int
iddict_contains_key(IdentityDictObject *self, PyObject *key)
{
    return self != NULL && iddict_lookup_entry(self, key) != NULL;
}

static int
iddict_contains(PyObject *op, PyObject *key)
{
    return iddict_contains_key((IdentityDictObject *)op, key);
}

static int
iddict_copy_entries(IdentityDictObject *dest, IdentityDictObject *src)
{
    if (src->ma_used == 0) {
        return 0;
    }
    IdentityDictKeysObject *source = src->ma_keys;
    Py_ssize_t capacity = MIN_CAPACITY;
    while (iddict_usable_entries(capacity) < src->ma_used) {
        capacity *= 2;
    }
    if (iddict_table_alloc(dest, capacity) < 0) {
        return -1;
    }
    IdentityDictKeysObject *target = dest->ma_keys;
    IdentityDictEntry *entries = iddict_entries(source);
    if (capacity == iddict_table_capacity(source) &&
        source->dk_usable == iddict_usable_entries(capacity) - src->ma_used) {
        size_t bytes = iddict_index_bytes(source);
        memcpy(target->dk_indices, source->dk_indices, bytes);
        IdentityDictEntry *copied = iddict_entries(target);
        memcpy(copied, entries, (size_t)source->dk_nentries * sizeof(*copied));
        for (Py_ssize_t i = 0; i < source->dk_nentries; ++i) {
            Py_INCREF(copied[i].me_key);
            Py_INCREF(copied[i].me_value);
        }
        target->dk_usable = source->dk_usable;
        dest->ma_used = target->dk_nentries = source->dk_nentries;
    }
    else {
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(source, &pos)) != NULL) {
            Py_INCREF(entry->me_key);
            Py_INCREF(entry->me_value);
            Py_ssize_t slot = iddict_find_empty_slot(target, Py_HashPointer(entry->me_key));
            iddict_append_entry(dest, slot, *entry);
        }
    }
    ++dest->version;
    return 0;
}

static IdentityDictObject *
iddict_copy_as(IdentityDictObject *self, PyTypeObject *type)
{
    IdentityDictObject *copy = (IdentityDictObject *)iddict_new(type, NULL, NULL);
    if (copy != NULL && iddict_copy_entries(copy, self) < 0) {
        Py_CLEAR(copy);
    }
    return copy;
}

IdentityDictObject *
iddict_copy_exact(IdentityDictObject *self)
{
    return iddict_copy_as(self, &IdentityDictType);
}

static int
iddict_merge_mapping(PyObject *self, PyObject *other, PyObject *keys)
{
    PyObject *it = PyObject_GetIter(keys);
    if (it == NULL) {
        return -1;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        PyObject *value = PyObject_GetItem(other, key);
        status = value == NULL ? -1 : PyObject_SetItem(self, key, value);
        Py_XDECREF(value);
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(it);
    return status;
}

static int
iddict_merge_pairs(PyObject *self, PyObject *iterable)
{
    int exact = Py_IS_TYPE(self, &IdentityDictType);
    int is_list = exact && PyList_CheckExact(iterable);
    int is_tuple = exact && PyTuple_CheckExact(iterable);
    PyObject *it = NULL;
    if (!is_list && !is_tuple) {
        it = PyObject_GetIter(iterable);
        if (it == NULL) {
            return -1;
        }
    }
    int status = 0;
    for (Py_ssize_t i = 0; ; ++i) {
        PyObject *item;
        if (it != NULL) {
            status = PyIter_NextItem(it, &item);
            if (status <= 0) {
                break;
            }
        }
        else {
            /* Replacing a value can run a finalizer that mutates the list.
               Read its current length and hold the pair across each write. */
            Py_ssize_t size = is_list ? PyList_GET_SIZE(iterable) : PyTuple_GET_SIZE(iterable);
            if (i >= size) {
                break;
            }
            item = Py_NewRef(is_list ? PyList_GET_ITEM(iterable, i) : PyTuple_GET_ITEM(iterable, i));
        }
        if (PyTuple_CheckExact(item) && PyTuple_GET_SIZE(item) == 2) {
            PyObject *key = PyTuple_GET_ITEM(item, 0);
            PyObject *value = PyTuple_GET_ITEM(item, 1);
            status = exact ? iddict_setitem((IdentityDictObject *)self, key, value) :
                             PyObject_SetItem(self, key, value);
            Py_DECREF(item);
        }
        else {
            PyObject *pair = PySequence_Fast(item, "dictionary update element is not a sequence");
            Py_DECREF(item);
            if (pair == NULL) {
                status = -1;
                break;
            }
            Py_ssize_t size = PySequence_Fast_GET_SIZE(pair);
            if (size != 2) {
                PyErr_Format(PyExc_ValueError,
                             "dictionary update sequence element #%zd has length %zd; 2 is required",
                             i, size);
                status = -1;
            }
            else {
                PyObject *key = Py_NewRef(PySequence_Fast_GET_ITEM(pair, 0));
                PyObject *value = Py_NewRef(PySequence_Fast_GET_ITEM(pair, 1));
                status = exact ? iddict_setitem((IdentityDictObject *)self, key, value) :
                                 PyObject_SetItem(self, key, value);
                Py_DECREF(key);
                Py_DECREF(value);
            }
            Py_DECREF(pair);
        }
        if (status < 0) {
            break;
        }
    }
    Py_XDECREF(it);
    return status;
}

static int
iddict_update_internal(PyObject *self, PyObject *other)
{
    if (Py_IS_TYPE(self, &IdentityDictType) && Py_IS_TYPE(other, &IdentityDictType)) {
        if (self == other) {
            return 0;
        }
        IdentityDictObject *dest = (IdentityDictObject *)self;
        IdentityDictObject *src = (IdentityDictObject *)other;
        if (dest->ma_keys == NULL) {
            return iddict_copy_entries(dest, src);
        }
        uint64_t version = src->version;
        for (Py_ssize_t i = 0; src->ma_keys != NULL && i < src->ma_keys->dk_nentries; ++i) {
            IdentityDictEntry entry = iddict_entries(src->ma_keys)[i];
            if (entry.me_key == NULL) {
                continue;
            }
            /* A replaced value's finalizer may mutate the source mapping. */
            if (iddict_setitem(dest, entry.me_key, entry.me_value) < 0) {
                return -1;
            }
            if (src->version != version) {
                PyErr_SetString(PyExc_RuntimeError, "IdentityDict changed during update");
                return -1;
            }
        }
        return 0;
    }
    PyObject *method;
    int has_keys = PyObject_GetOptionalAttrString(other, "keys", &method);
    if (has_keys < 0) {
        return -1;
    }
    if (!has_keys) {
        return iddict_merge_pairs(self, other);
    }
    PyObject *keys = PyObject_CallNoArgs(method);
    Py_DECREF(method);
    if (keys == NULL) {
        return -1;
    }
    int result = iddict_merge_mapping(self, other, keys);
    Py_DECREF(keys);
    return result;
}

static int
iddict_init(PyObject *self, PyObject *args, PyObject *kwargs)
{
    PyObject *other = NULL;
    if (!PyArg_UnpackTuple(args, "IdentityDict", 0, 1, &other)) {
        return -1;
    }
    if (other != NULL && iddict_update_internal(self, other) < 0) {
        return -1;
    }
    if (kwargs != NULL) {
        PyObject *keys = PyDict_Keys(kwargs);
        if (keys == NULL) {
            return -1;
        }
        int result = iddict_merge_mapping(self, kwargs, keys);
        Py_DECREF(keys);
        return result;
    }
    return 0;
}

static PyObject *
iddict_update(PyObject *self, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    if (nargs > 1) {
        PyErr_Format(PyExc_TypeError, "update expected at most 1 argument, got %zd", nargs);
        return NULL;
    }
    if (nargs == 1 && iddict_update_internal(self, args[0]) < 0) {
        return NULL;
    }
    if (kwnames != NULL) {
        Py_ssize_t nkwargs = PyTuple_GET_SIZE(kwnames);
        for (Py_ssize_t i = 0; i < nkwargs; ++i) {
            if (PyObject_SetItem(self, PyTuple_GET_ITEM(kwnames, i), args[nargs + i]) < 0) {
                return NULL;
            }
        }
    }
    Py_RETURN_NONE;
}

static PyObject *
iddict_clear(PyObject *self, PyObject *Py_UNUSED(ignored))
{
    iddict_clear_internal((IdentityDictObject *)self);
    Py_RETURN_NONE;
}

static PyObject *
iddict_get(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *key, *fallback = Py_None;
    if (!PyArg_ParseArray(args, nargs, "O|O:get", &key, &fallback)) {
        return NULL;
    }
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        PyObject *value = iddict_value_ref((IdentityDictObject *)self, key);
        return value == NULL ? Py_NewRef(fallback) : value;
    }
    PyObject *value = PyObject_GetItem(self, key);
    if (value == NULL && PyErr_ExceptionMatches(PyExc_KeyError)) {
        PyErr_Clear();
        return Py_NewRef(fallback);
    }
    return value;
}

static PyObject *
iddict_setdefault(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *key, *fallback = Py_None;
    if (!PyArg_ParseArray(args, nargs, "O|O:setdefault", &key, &fallback)) {
        return NULL;
    }
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        IdentityDictObject *mapping = (IdentityDictObject *)self;
        Py_hash_t hash = Py_HashPointer(key);
        Py_ssize_t slot = INDEX_EMPTY;
        if (mapping->ma_keys != NULL) {
            Py_ssize_t index = iddict_lookup_slot(mapping->ma_keys, key, hash, &slot);
            if (index >= 0) {
                return Py_NewRef(iddict_entries(mapping->ma_keys)[index].me_value);
            }
        }
        if (iddict_insert_missing(mapping, key, fallback, hash, slot) < 0) {
            return NULL;
        }
        return Py_NewRef(fallback);
    }
    PyObject *value = PyObject_GetItem(self, key);
    if (value != NULL || !PyErr_ExceptionMatches(PyExc_KeyError)) {
        return value;
    }
    PyErr_Clear();
    if (PyObject_SetItem(self, key, fallback) < 0) {
        return NULL;
    }
    return Py_NewRef(fallback);
}

static PyObject *
iddict_pop(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *key, *fallback = NULL;
    if (!PyArg_ParseArray(args, nargs, "O|O:pop", &key, &fallback)) {
        return NULL;
    }
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        IdentityDictObject *mapping = (IdentityDictObject *)self;
        if (mapping->ma_used != 0) {
            Py_ssize_t slot;
            Py_ssize_t index = iddict_lookup_slot(mapping->ma_keys, key, Py_HashPointer(key), &slot);
            if (index >= 0) {
                return iddict_pop_at(mapping, slot, index);
            }
        }
        if (fallback != NULL) {
            return Py_NewRef(fallback);
        }
        iddict_key_error(key);
        return NULL;
    }
    PyObject *value = PyObject_GetItem(self, key);
    if (value == NULL) {
        if (fallback != NULL && PyErr_ExceptionMatches(PyExc_KeyError)) {
            PyErr_Clear();
            return Py_NewRef(fallback);
        }
        return NULL;
    }
    if (PyObject_DelItem(self, key) < 0) {
        Py_DECREF(value);
        return NULL;
    }
    return value;
}

static PyObject *
iddict_popitem(PyObject *self, PyObject *Py_UNUSED(ignored))
{
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        IdentityDictObject *mapping = (IdentityDictObject *)self;
        PyObject *item = PyTuple_New(2);
        if (item == NULL) {
            return NULL;
        }
        if (mapping->ma_used == 0) {
            Py_DECREF(item);
            PyErr_SetString(PyExc_KeyError, "IdentityDict is empty");
            return NULL;
        }
        Py_ssize_t index = mapping->ma_keys->dk_nentries - 1;
        PyObject *key = iddict_entries(mapping->ma_keys)[index].me_key;
        Py_ssize_t slot;
        iddict_lookup_slot(mapping->ma_keys, key, Py_HashPointer(key), &slot);
        PyTuple_SET_ITEM(item, 0, Py_NewRef(key));
        PyTuple_SET_ITEM(item, 1, iddict_pop_at(mapping, slot, index));
        return item;
    }
    PyObject *it = iddictiter_new((IdentityDictObject *)self, IDDICT_ITEMS, 1);
    if (it == NULL) {
        return NULL;
    }
    PyObject *item;
    int found = PyIter_NextItem(it, &item);
    Py_DECREF(it);
    if (found == 0) {
        PyErr_SetString(PyExc_KeyError, "IdentityDict is empty");
    }
    if (found <= 0) {
        return NULL;
    }
    if (PyObject_DelItem(self, PyTuple_GET_ITEM(item, 0)) < 0) {
        Py_DECREF(item);
        return NULL;
    }
    return item;
}

static PyObject *
iddict_copy(PyObject *self, PyObject *Py_UNUSED(ignored))
{
    PyObject *result = (PyObject *)iddict_copy_as((IdentityDictObject *)self, Py_TYPE(self));
    if (result == NULL || Py_IS_TYPE(self, &IdentityDictType)) {
        return result;
    }

    /* Copy the ordinary Python attributes of the subtype without running
       its constructor or opting into custom serialization hooks. */
    PyObject *getstate = PyObject_GetAttrString((PyObject *)&PyBaseObject_Type, "__getstate__");
    PyObject *state = getstate == NULL ? NULL : PyObject_CallOneArg(getstate, self);
    Py_XDECREF(getstate);
    if (state == NULL) {
        Py_DECREF(result);
        return NULL;
    }
    PyObject *attributes = state;
    PyObject *slots = NULL;
    if (PyTuple_Check(state)) {
        attributes = PyTuple_GET_ITEM(state, 0);
        slots = PyTuple_GET_ITEM(state, 1);
    }
    if (attributes != Py_None) {
        PyObject *dict = PyDict_Copy(attributes);
        if (dict == NULL || PyObject_GenericSetDict(result, dict, NULL) < 0) {
            Py_CLEAR(result);
        }
        Py_XDECREF(dict);
    }
    if (result != NULL && slots != NULL) {
        Py_ssize_t pos = 0;
        PyObject *name;
        PyObject *value;
        while (PyDict_Next(slots, &pos, &name, &value)) {
            if (PyObject_GenericSetAttr(result, name, value) < 0) {
                Py_CLEAR(result);
                break;
            }
        }
    }
    Py_DECREF(state);
    return result;
}

static PyObject *
iddict_fromkeys(PyObject *type, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *keys, *value = Py_None;
    if (!PyArg_ParseArray(args, nargs, "O|O:fromkeys", &keys, &value)) {
        return NULL;
    }
    PyObject *result = PyObject_CallNoArgs(type);
    if (result == NULL) {
        return NULL;
    }
    PyObject *it = PyObject_GetIter(keys);
    if (it == NULL) {
        Py_DECREF(result);
        return NULL;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        status = PyObject_SetItem(result, key, value);
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(it);
    if (status < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static PyObject *
iddict_reduce(IdentityDictObject *self, PyObject *Py_UNUSED(ignored))
{
    /* Rebuild the native storage without calling a subclass constructor.
       The pickle protocol restores the entries and then the instance state. */
    PyObject *newobj = PyObject_GetAttrString((PyObject *)&IdentityDictType, "__new__");
    if (newobj == NULL) {
        return NULL;
    }
    PyObject *args = PyTuple_Pack(1, Py_TYPE(self));
    if (args == NULL) {
        Py_DECREF(newobj);
        return NULL;
    }
    PyObject *state = PyObject_CallMethod((PyObject *)self, "__getstate__", NULL);
    PyObject *result = NULL;
    if (state != NULL) {
        PyObject *items = iddictiter_new(self, IDDICT_ITEMS, 0);
        if (items != NULL) {
            result = PyTuple_Pack(5, newobj, args, state, Py_None, items);
            Py_DECREF(items);
        }
        Py_DECREF(state);
    }
    Py_DECREF(args);
    Py_DECREF(newobj);
    return result;
}

static PyObject *
iddict_richcompare(PyObject *left, PyObject *right, int op)
{
    if (!PyObject_TypeCheck(right, &IdentityDictType) || (op != Py_EQ && op != Py_NE)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    IdentityDictObject *a = (IdentityDictObject *)left;
    IdentityDictObject *b = (IdentityDictObject *)right;
    if (a == b) {
        return PyBool_FromLong(op == Py_EQ);
    }
    if (a->ma_used != b->ma_used) {
        return PyBool_FromLong(op == Py_NE);
    }

    uint64_t a_version = a->version;
    uint64_t b_version = b->version;
    for (Py_ssize_t i = 0; a->ma_keys != NULL && i < a->ma_keys->dk_nentries; ++i) {
        IdentityDictEntry entry = iddict_entries(a->ma_keys)[i];
        if (entry.me_key == NULL) {
            continue;
        }
        PyObject *other_value = iddict_value_ref(b, entry.me_key);
        if (other_value == NULL) {
            return PyBool_FromLong(op == Py_NE);
        }
        Py_INCREF(entry.me_value);
        int equal = PyObject_RichCompareBool(entry.me_value, other_value, Py_EQ);
        Py_DECREF(other_value);
        Py_DECREF(entry.me_value);
        if (equal < 0) {
            return NULL;
        }
        if (a->version != a_version || b->version != b_version) {
            PyErr_SetString(PyExc_RuntimeError, "IdentityDict mutated during comparison");
            return NULL;
        }
        if (!equal) {
            return PyBool_FromLong(op == Py_NE);
        }
    }
    return PyBool_FromLong(op == Py_EQ);
}

static PyObject *
iddict_repr(IdentityDictObject *self)
{
    PyObject *op = (PyObject *)self;
    int entered = Py_ReprEnter(op);
    if (entered < 0) {
        return NULL;
    }
    PyObject *result = NULL;
    PyObject *name = PyType_GetName(Py_TYPE(self));
    if (name == NULL) {
        goto done;
    }
    if (entered) {
        result = PyUnicode_FromFormat("%U(...)", name);
    }
    else if (self->ma_used == 0) {
        result = PyUnicode_FromFormat("%U()", name);
    }
    else {
        PyObject *it = iddictiter_new(self, IDDICT_ITEMS, 0);
        if (it == NULL) {
            goto done;
        }
        PyObject *items = PySequence_List(it);
        Py_DECREF(it);
        if (items != NULL) {
            result = PyUnicode_FromFormat("%U(%R)", name, items);
            Py_DECREF(items);
        }
    }

done:
    Py_XDECREF(name);
    if (!entered) {
        Py_ReprLeave(op);
    }
    return result;
}

static PyObject *
iddict_iter(IdentityDictObject *self)
{
    return iddictiter_new(self, IDDICT_KEYS, 0);
}

static PyObject *
iddict_reversed(IdentityDictObject *self, PyObject *Py_UNUSED(ignored))
{
    return iddictiter_new(self, IDDICT_KEYS, 1);
}

static PyObject *
iddict_keys(IdentityDictObject *self, PyObject *Py_UNUSED(ignored))
{
    return iddictview_new(self, IDDICT_KEYS);
}

static PyObject *
iddict_items(IdentityDictObject *self, PyObject *Py_UNUSED(ignored))
{
    return iddictview_new(self, IDDICT_ITEMS);
}

static PyObject *
iddict_values(IdentityDictObject *self, PyObject *Py_UNUSED(ignored))
{
    return iddictview_new(self, IDDICT_VALUES);
}

static PyObject *
iddict_or(PyObject *left, PyObject *right)
{
    /* The binary slot also runs for reflected calls with the native dict first. */
    if (!PyObject_TypeCheck(left, &IdentityDictType) ||
        !(PyObject_TypeCheck(right, &IdentityDictType) || PyAnyDict_Check(right))) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    PyObject *result = iddict_copy(left, NULL);
    if (result != NULL && iddict_update_internal(result, right) < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static PyObject *
iddict_ior(PyObject *self, PyObject *other)
{
    if (iddict_update_internal(self, other) < 0) {
        return NULL;
    }
    return Py_NewRef(self);
}

static PyObject *
iddict_sizeof(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    IdentityDictObject *self = (IdentityDictObject *)op;
    size_t size = (size_t)Py_TYPE(self)->tp_basicsize;
    if (self->ma_keys != NULL) {
        size += iddict_table_size(iddict_index_bytes(self->ma_keys), iddict_table_capacity(self->ma_keys));
    }
    return PyLong_FromSize_t(size);
}

static PyMethodDef iddict_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__copy__", iddict_copy, METH_NOARGS, NULL},
    {"__reduce__", (PyCFunction)iddict_reduce, METH_NOARGS, NULL},
    {"__sizeof__", iddict_sizeof, METH_NOARGS, "Size of the object and its table in memory."},
    {"__reversed__", (PyCFunction)iddict_reversed, METH_NOARGS, NULL},
    {"clear", iddict_clear, METH_NOARGS, NULL},
    {"copy", iddict_copy, METH_NOARGS, NULL},
    {"fromkeys", (PyCFunction)(void(*)(void))iddict_fromkeys, METH_FASTCALL | METH_CLASS, NULL},
    {"get", (PyCFunction)(void(*)(void))iddict_get, METH_FASTCALL, NULL},
    {"items", (PyCFunction)iddict_items, METH_NOARGS, NULL},
    {"keys", (PyCFunction)iddict_keys, METH_NOARGS, NULL},
    {"pop", (PyCFunction)(void(*)(void))iddict_pop, METH_FASTCALL, NULL},
    {"popitem", iddict_popitem, METH_NOARGS, NULL},
    {"setdefault", (PyCFunction)(void(*)(void))iddict_setdefault, METH_FASTCALL, NULL},
    {"update", (PyCFunction)(void(*)(void))iddict_update, METH_FASTCALL | METH_KEYWORDS, NULL},
    {"values", (PyCFunction)iddict_values, METH_NOARGS, NULL},
    {NULL},
};

static PyMappingMethods iddict_as_mapping = {
    .mp_length = iddict_length,
    .mp_subscript = iddict_subscript,
    .mp_ass_subscript = iddict_ass_subscript,
};

static PySequenceMethods iddict_as_sequence = {
    .sq_contains = iddict_contains,
};

static PyNumberMethods iddict_as_number = {
    .nb_or = iddict_or,
    .nb_inplace_or = iddict_ior,
};

static PyTypeObject IdentityDictType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.IdentityDict",
    .tp_basicsize = sizeof(IdentityDictObject),
    .tp_dealloc = (destructor)iddict_dealloc,
    .tp_repr = (reprfunc)iddict_repr,
    .tp_as_number = &iddict_as_number,
    .tp_as_sequence = &iddict_as_sequence,
    .tp_as_mapping = &iddict_as_mapping,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_BASETYPE,
    .tp_doc = "Mapping whose keys are compared by object identity.",
    .tp_traverse = (traverseproc)iddict_traverse,
    .tp_clear = (inquiry)iddict_clear_internal,
    .tp_richcompare = iddict_richcompare,
    .tp_iter = (getiterfunc)iddict_iter,
    .tp_methods = iddict_methods,
    .tp_init = iddict_init,
    .tp_new = iddict_new,
};

static struct PyModuleDef identity_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_identity",
    .m_size = 0,
};

PyMODINIT_FUNC
PyInit__identity(void)
{
    PyObject *module = PyModule_Create(&identity_module);
    if (module == NULL) {
        return NULL;
    }
    PyObject *abc = PyImport_ImportModule("collections.abc");
    if (abc == NULL || PyModule_AddType(module, &IdentityDictType) < 0 ||
        iddict_views_ready(abc) < 0 || idset_ready(module, abc) < 0) {
        Py_XDECREF(abc);
        Py_DECREF(module);
        return NULL;
    }
    PyObject *mapping = PyObject_GetAttrString(abc, "MutableMapping");
    Py_DECREF(abc);
    if (mapping == NULL) {
        Py_DECREF(module);
        return NULL;
    }
    PyObject *registered = PyObject_CallMethod(mapping, "register", "O", &IdentityDictType);
    Py_DECREF(mapping);
    if (registered == NULL) {
        Py_DECREF(module);
        return NULL;
    }
    Py_DECREF(registered);
    return module;
}
