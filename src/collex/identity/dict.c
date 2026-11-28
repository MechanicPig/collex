#include "dict.h"
#include <stddef.h>
#include <string.h>

static PyTypeObject IdentityDictType;

#define INDEX_EMPTY (-1)
#define INDEX_DUMMY (-2)
#define MIN_CAPACITY 8

static Py_ssize_t
table_capacity(const IdentityDictKeysObject *keys)
{
    return (Py_ssize_t)1 << keys->dk_log2_size;
}

static Py_ssize_t
usable_entries(Py_ssize_t capacity)
{
    return capacity - capacity / 3 - 1;
}

static Py_ssize_t
get_index(const IdentityDictKeysObject *keys, size_t slot)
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
set_index(IdentityDictKeysObject *keys, size_t slot, Py_ssize_t index)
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

static Py_ssize_t
probe_slot(IdentityDictObject *self, PyObject *key, Py_hash_t hash)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    IdentityEntry *entries = identity_entries(keys);
    size_t mask = (size_t)table_capacity(keys) - 1;
    size_t perturb = (size_t)hash;
    size_t slot = perturb & mask;
    Py_ssize_t dummy = INDEX_EMPTY;

    for (;;) {
        Py_ssize_t index = get_index(keys, slot);
        if (index == INDEX_EMPTY) {
            return dummy == INDEX_EMPTY ? (Py_ssize_t)slot : dummy;
        }
        if (index == INDEX_DUMMY) {
            if (dummy == INDEX_EMPTY) {
                dummy = (Py_ssize_t)slot;
            }
        }
        else if (entries[index].me_key == key) {
            return (Py_ssize_t)slot;
        }
        perturb >>= 5;
        slot = (slot * 5 + perturb + 1) & mask;
    }
}

static Py_ssize_t
find_slot(IdentityDictObject *self, PyObject *key)
{
    return probe_slot(self, key, Py_HashPointer(key));
}

static void
append_entry(IdentityDictObject *self, Py_ssize_t slot, IdentityEntry entry)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    set_index(keys, (size_t)slot, keys->dk_nentries);
    identity_entries(keys)[keys->dk_nentries++] = entry;
    --keys->dk_usable;
    ++self->ma_used;
}

static size_t
table_size(size_t index_bytes, Py_ssize_t capacity)
{
    return offsetof(IdentityDictKeysObject, dk_indices) + index_bytes +
           (size_t)usable_entries(capacity) * sizeof(IdentityEntry);
}

static int
allocate_table(IdentityDictObject *self, Py_ssize_t capacity)
{
    if ((size_t)capacity > PY_SSIZE_T_MAX / (sizeof(IdentityEntry) + sizeof(int64_t))) {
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
    IdentityDictKeysObject *keys = PyMem_Malloc(table_size(index_bytes, capacity));
    if (keys == NULL) {
        PyErr_NoMemory();
        return -1;
    }
    *keys = (IdentityDictKeysObject){
        .dk_refcnt = 1,
        .dk_log2_size = log2_size,
        .dk_log2_index_bytes = log2_index_bytes,
        .dk_usable = usable_entries(capacity),
    };
    memset(keys->dk_indices, INDEX_EMPTY, index_bytes);
    self->ma_keys = keys;
    self->ma_used = 0;
    return 0;
}

static int
resize_table(IdentityDictObject *self)
{
    IdentityDictKeysObject *old = self->ma_keys;
    Py_ssize_t capacity = MIN_CAPACITY;
    if (old != NULL) {
        capacity = table_capacity(old);
        if (self->ma_used >= usable_entries(capacity) / 2) {
            if (capacity > PY_SSIZE_T_MAX / 2) {
                PyErr_NoMemory();
                return -1;
            }
            capacity *= 2;
        }
    }
    if (allocate_table(self, capacity) < 0) {
        return -1;
    }
    if (old != NULL) {
        IdentityEntry *entries = identity_entries(old);
        for (Py_ssize_t i = 0; i < old->dk_nentries; ++i) {
            IdentityEntry entry = entries[i];
            if (entry.me_key != NULL) {
                append_entry(self, find_slot(self, entry.me_key), entry);
            }
        }
        PyMem_Free(old);
    }
    return 0;
}

static int
identity_table_traverse(IdentityDictObject *self, visitproc visit, void *arg)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    if (keys != NULL) {
        IdentityEntry *entries = identity_entries(keys);
        for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
            Py_VISIT(entries[i].me_key);
            Py_VISIT(entries[i].me_value);
        }
    }
    return 0;
}

static int
identity_table_clear(IdentityDictObject *self)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    if (keys == NULL) {
        return 0;
    }
    self->ma_keys = NULL;
    if (self->ma_used != 0) {
        self->ma_used = 0;
        ++self->_ma_watcher_tag;
    }

    /* Finalizers see the empty table and may safely insert new entries. */
    IdentityEntry *entries = identity_entries(keys);
    for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
        Py_XDECREF(entries[i].me_key);
        Py_XDECREF(entries[i].me_value);
    }
    PyMem_Free(keys);
    return 0;
}

static void
identity_table_dealloc(IdentityDictObject *self)
{
    PyObject_GC_UnTrack(self);
    identity_table_clear(self);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *
identity_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    return type->tp_alloc(type, 0);
}

static void
identity_key_error(PyObject *key)
{
    PyObject *args = PyTuple_Pack(1, key);
    if (args != NULL) {
        PyErr_SetObject(PyExc_KeyError, args);
        Py_DECREF(args);
    }
}

static IdentityEntry *
lookup_entry(IdentityDictObject *self, PyObject *key)
{
    if (self->ma_used == 0) {
        return NULL;
    }
    Py_ssize_t index = get_index(self->ma_keys, (size_t)find_slot(self, key));
    return index < 0 ? NULL : &identity_entries(self->ma_keys)[index];
}

PyObject *
identity_value_ref(IdentityDictObject *self, PyObject *key)
{
    IdentityEntry *entry = lookup_entry(self, key);
    return entry == NULL ? NULL : Py_NewRef(entry->me_value);
}

static PyObject *
identity_subscript(PyObject *op, PyObject *key)
{
    PyObject *value = identity_value_ref((IdentityDictObject *)op, key);
    if (value == NULL) {
        identity_key_error(key);
    }
    return value;
}

static PyObject *
pop_at(IdentityDictObject *self, Py_ssize_t slot)
{
    IdentityDictKeysObject *keys = self->ma_keys;
    IdentityEntry *entries = identity_entries(keys);
    IdentityEntry *entry = &entries[get_index(keys, (size_t)slot)];
    IdentityEntry old = *entry;
    *entry = (IdentityEntry){0};
    set_index(keys, (size_t)slot, INDEX_DUMMY);
    --self->ma_used;
    while (keys->dk_nentries > 0 && entries[keys->dk_nentries - 1].me_key == NULL) {
        --keys->dk_nentries;
    }
    ++self->_ma_watcher_tag;
    Py_DECREF(old.me_key);
    return old.me_value;
}

static int
identity_table_discard(IdentityDictObject *self, PyObject *key)
{
    if (self->ma_used != 0) {
        Py_ssize_t slot = find_slot(self, key);
        if (get_index(self->ma_keys, (size_t)slot) >= 0) {
            Py_DECREF(pop_at(self, slot));
            return 1;
        }
    }
    return 0;
}

int
identity_remove(IdentityDictObject *self, PyObject *key)
{
    if (identity_table_discard(self, key)) {
        return 0;
    }
    identity_key_error(key);
    return -1;
}

static int
insert_missing(IdentityDictObject *self, PyObject *key, PyObject *value,
               Py_hash_t hash, Py_ssize_t slot)
{
    if (self->ma_keys == NULL || self->ma_keys->dk_usable == 0) {
        if (resize_table(self) < 0) {
            return -1;
        }
        slot = probe_slot(self, key, hash);
    }
    append_entry(self, slot, (IdentityEntry){Py_NewRef(key), Py_NewRef(value)});
    ++self->_ma_watcher_tag;
    return 0;
}

static int
identity_ass_subscript(PyObject *op, PyObject *key, PyObject *value)
{
    IdentityDictObject *self = (IdentityDictObject *)op;
    if (value == NULL) {
        return identity_remove(self, key);
    }
    Py_hash_t hash = Py_HashPointer(key);
    Py_ssize_t slot = INDEX_EMPTY;
    if (self->ma_keys != NULL) {
        slot = probe_slot(self, key, hash);
        Py_ssize_t index = get_index(self->ma_keys, (size_t)slot);
        if (index >= 0) {
            IdentityEntry *entry = &identity_entries(self->ma_keys)[index];
            PyObject *old = entry->me_value;
            if (old != value) {
                entry->me_value = Py_NewRef(value);
                Py_DECREF(old);
            }
            return 0;
        }
    }
    return insert_missing(self, key, value, hash, slot);
}

static Py_ssize_t
identity_length(PyObject *op)
{
    return ((IdentityDictObject *)op)->ma_used;
}

static int
identity_table_contains(PyObject *op, PyObject *key)
{
    return lookup_entry((IdentityDictObject *)op, key) != NULL;
}

static int
identity_table_copy(IdentityDictObject *dest, IdentityDictObject *src)
{
    if (src->ma_used == 0) {
        return 0;
    }
    IdentityDictKeysObject *source = src->ma_keys;
    Py_ssize_t capacity = MIN_CAPACITY;
    while (usable_entries(capacity) < src->ma_used) {
        capacity *= 2;
    }
    if (allocate_table(dest, capacity) < 0) {
        return -1;
    }
    IdentityDictKeysObject *target = dest->ma_keys;
    IdentityEntry *entries = identity_entries(source);
    if (capacity == table_capacity(source) &&
        source->dk_usable == usable_entries(capacity) - src->ma_used) {
        size_t bytes = identity_index_bytes(source);
        memcpy(target->dk_indices, source->dk_indices, bytes);
        IdentityEntry *copied = identity_entries(target);
        memcpy(copied, entries, (size_t)source->dk_nentries * sizeof(*copied));
        for (Py_ssize_t i = 0; i < source->dk_nentries; ++i) {
            Py_INCREF(copied[i].me_key);
            Py_INCREF(copied[i].me_value);
        }
        target->dk_usable = source->dk_usable;
        dest->ma_used = target->dk_nentries = source->dk_nentries;
    }
    else {
        for (Py_ssize_t i = 0; i < source->dk_nentries; ++i) {
            IdentityEntry entry = entries[i];
            if (entry.me_key != NULL) {
                Py_INCREF(entry.me_key);
                Py_INCREF(entry.me_value);
                append_entry(dest, find_slot(dest, entry.me_key), entry);
            }
        }
    }
    ++dest->_ma_watcher_tag;
    return 0;
}

IdentityDictObject *
identity_copy_exact(IdentityDictObject *source)
{
    IdentityDictObject *copy = (IdentityDictObject *)identity_new(&IdentityDictType, NULL, NULL);
    if (copy != NULL && identity_table_copy(copy, source) < 0) {
        Py_CLEAR(copy);
    }
    return copy;
}

static int
update_from_mapping(PyObject *self, PyObject *source, PyObject *keys)
{
    PyObject *iterator = PyObject_GetIter(keys);
    if (iterator == NULL) {
        return -1;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(iterator, &key)) > 0) {
        PyObject *value = PyObject_GetItem(source, key);
        status = value == NULL ? -1 : PyObject_SetItem(self, key, value);
        Py_XDECREF(value);
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(iterator);
    return status;
}

static int
update_from_sequence(PyObject *self, PyObject *source)
{
    PyObject *iterator = PyObject_GetIter(source);
    if (iterator == NULL) {
        return -1;
    }
    PyObject *item;
    int status;
    Py_ssize_t i = 0;
    while ((status = PyIter_NextItem(iterator, &item)) > 0) {
        if (PyTuple_CheckExact(item) && PyTuple_GET_SIZE(item) == 2) {
            status = PyObject_SetItem(self, PyTuple_GET_ITEM(item, 0), PyTuple_GET_ITEM(item, 1));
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
                status = PyObject_SetItem(self, key, value);
                Py_DECREF(key);
                Py_DECREF(value);
            }
            Py_DECREF(pair);
        }
        if (status < 0) {
            break;
        }
        ++i;
    }
    Py_DECREF(iterator);
    return status;
}

static int
update_from_object(PyObject *self, PyObject *source)
{
    if (Py_IS_TYPE(self, &IdentityDictType) && Py_IS_TYPE(source, &IdentityDictType)) {
        if (self == source) {
            return 0;
        }
        IdentityDictObject *dest = (IdentityDictObject *)self;
        IdentityDictObject *src = (IdentityDictObject *)source;
        if (dest->ma_keys == NULL) {
            return identity_table_copy(dest, src);
        }
        uint64_t version = src->_ma_watcher_tag;
        for (Py_ssize_t i = 0; src->ma_keys != NULL && i < src->ma_keys->dk_nentries; ++i) {
            IdentityEntry entry = identity_entries(src->ma_keys)[i];
            if (entry.me_key == NULL) {
                continue;
            }
            /* A replaced value's finalizer may mutate the source. */
            if (identity_ass_subscript(self, entry.me_key, entry.me_value) < 0) {
                return -1;
            }
            if (src->_ma_watcher_tag != version) {
                PyErr_SetString(PyExc_RuntimeError, "IdentityDict changed during update");
                return -1;
            }
        }
        return 0;
    }
    PyObject *method;
    int has_keys = PyObject_GetOptionalAttrString(source, "keys", &method);
    if (has_keys < 0) {
        return -1;
    }
    if (!has_keys) {
        return update_from_sequence(self, source);
    }
    PyObject *keys = PyObject_CallNoArgs(method);
    Py_DECREF(method);
    if (keys == NULL) {
        return -1;
    }
    int result = update_from_mapping(self, source, keys);
    Py_DECREF(keys);
    return result;
}

static int
identity_init(PyObject *self, PyObject *args, PyObject *kwargs)
{
    PyObject *source = NULL;
    if (!PyArg_UnpackTuple(args, "IdentityDict", 0, 1, &source)) {
        return -1;
    }
    if (source != NULL && update_from_object(self, source) < 0) {
        return -1;
    }
    if (kwargs != NULL) {
        PyObject *keys = PyDict_Keys(kwargs);
        if (keys == NULL) {
            return -1;
        }
        int result = update_from_mapping(self, kwargs, keys);
        Py_DECREF(keys);
        return result;
    }
    return 0;
}

static PyObject *
identity_update(PyObject *self, PyObject *args, PyObject *kwargs)
{
    if (identity_init(self, args, kwargs) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
identity_clear_method(PyObject *op, PyObject *ignored)
{
    identity_table_clear((IdentityDictObject *)op);
    Py_RETURN_NONE;
}

static PyObject *
identity_get(PyObject *self, PyObject *args)
{
    PyObject *key, *fallback = Py_None;
    if (!PyArg_UnpackTuple(args, "get", 1, 2, &key, &fallback)) {
        return NULL;
    }
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        PyObject *value = identity_value_ref((IdentityDictObject *)self, key);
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
identity_setdefault(PyObject *self, PyObject *args)
{
    PyObject *key, *fallback = Py_None;
    if (!PyArg_UnpackTuple(args, "setdefault", 1, 2, &key, &fallback)) {
        return NULL;
    }
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        IdentityDictObject *mapping = (IdentityDictObject *)self;
        Py_hash_t hash = Py_HashPointer(key);
        Py_ssize_t slot = INDEX_EMPTY;
        if (mapping->ma_keys != NULL) {
            slot = probe_slot(mapping, key, hash);
            Py_ssize_t index = get_index(mapping->ma_keys, (size_t)slot);
            if (index >= 0) {
                return Py_NewRef(identity_entries(mapping->ma_keys)[index].me_value);
            }
        }
        if (insert_missing(mapping, key, fallback, hash, slot) < 0) {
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
identity_pop(PyObject *self, PyObject *args)
{
    PyObject *key, *fallback = NULL;
    if (!PyArg_UnpackTuple(args, "pop", 1, 2, &key, &fallback)) {
        return NULL;
    }
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        IdentityDictObject *mapping = (IdentityDictObject *)self;
        if (mapping->ma_used != 0) {
            Py_ssize_t slot = find_slot(mapping, key);
            if (get_index(mapping->ma_keys, (size_t)slot) >= 0) {
                return pop_at(mapping, slot);
            }
        }
        if (fallback != NULL) {
            return Py_NewRef(fallback);
        }
        identity_key_error(key);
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
identity_popitem(PyObject *self, PyObject *ignored)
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
        PyObject *key = identity_entries(mapping->ma_keys)[mapping->ma_keys->dk_nentries - 1].me_key;
        Py_ssize_t slot = find_slot(mapping, key);
        PyTuple_SET_ITEM(item, 0, Py_NewRef(key));
        PyTuple_SET_ITEM(item, 1, pop_at(mapping, slot));
        return item;
    }
    PyObject *iterator = identity_iter_new((IdentityDictObject *)self, IDENTITY_ITEMS, 1);
    if (iterator == NULL) {
        return NULL;
    }
    PyObject *item;
    int found = PyIter_NextItem(iterator, &item);
    Py_DECREF(iterator);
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
identity_copy(PyObject *self, PyObject *ignored)
{
    if (Py_IS_TYPE(self, &IdentityDictType)) {
        return (PyObject *)identity_copy_exact((IdentityDictObject *)self);
    }
    return PyObject_CallOneArg((PyObject *)Py_TYPE(self), self);
}

static PyObject *
identity_fromkeys(PyObject *type, PyObject *args)
{
    PyObject *keys, *value = Py_None;
    if (!PyArg_UnpackTuple(args, "fromkeys", 1, 2, &keys, &value)) {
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
identity_reduce(IdentityDictObject *self, PyObject *ignored)
{
    PyObject *args = PyTuple_New(0);
    if (args == NULL) {
        return NULL;
    }
    PyObject *state;
    if (PyObject_GetOptionalAttrString((PyObject *)self, "__dict__", &state) < 0) {
        Py_DECREF(args);
        return NULL;
    }
    PyObject *items = identity_iter_new(self, IDENTITY_ITEMS, 0);
    PyObject *result = items == NULL ? NULL :
        PyTuple_Pack(5, Py_TYPE(self), args, state == NULL ? Py_None : state, Py_None, items);
    Py_DECREF(args);
    Py_XDECREF(state);
    Py_XDECREF(items);
    return result;
}

static PyObject *
identity_richcompare(PyObject *left, PyObject *right, int op)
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

    uint64_t a_version = a->_ma_watcher_tag;
    uint64_t b_version = b->_ma_watcher_tag;
    for (Py_ssize_t i = 0; a->ma_keys != NULL && i < a->ma_keys->dk_nentries; ++i) {
        IdentityEntry entry = identity_entries(a->ma_keys)[i];
        if (entry.me_key == NULL) {
            continue;
        }
        PyObject *other_value = identity_value_ref(b, entry.me_key);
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
        if (a->_ma_watcher_tag != a_version || b->_ma_watcher_tag != b_version) {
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
identity_repr(IdentityDictObject *self)
{
    int entered = Py_ReprEnter((PyObject *)self);
    if (entered < 0) {
        return NULL;
    }
    if (entered) {
        return PyUnicode_FromString("...");
    }
    PyObject *iterator = identity_iter_new(self, IDENTITY_ITEMS, 0);
    PyObject *items = iterator == NULL ? NULL : PySequence_List(iterator);
    Py_XDECREF(iterator);
    PyObject *name = items == NULL ? NULL : PyType_GetName(Py_TYPE(self));
    PyObject *result = name == NULL ? NULL : PyUnicode_FromFormat("%U(%R)", name, items);
    Py_XDECREF(name);
    Py_XDECREF(items);
    Py_ReprLeave((PyObject *)self);
    return result;
}

static PyObject *
identity_iter(IdentityDictObject *self)
{
    return identity_iter_new(self, IDENTITY_KEYS, 0);
}

static PyObject *
identity_reversed(IdentityDictObject *self, PyObject *ignored)
{
    return identity_iter_new(self, IDENTITY_KEYS, 1);
}

static PyObject *
identity_keys(IdentityDictObject *self, PyObject *ignored)
{
    return identity_view_new(self, IDENTITY_KEYS);
}

static PyObject *
identity_items(IdentityDictObject *self, PyObject *ignored)
{
    return identity_view_new(self, IDENTITY_ITEMS);
}

static PyObject *
identity_values(IdentityDictObject *self, PyObject *ignored)
{
    return identity_view_new(self, IDENTITY_VALUES);
}

static PyObject *
identity_or(PyObject *left, PyObject *right)
{
    /* The binary slot also runs for reflected calls with the native dict first. */
    if (!PyObject_TypeCheck(left, &IdentityDictType) ||
        !(PyObject_TypeCheck(right, &IdentityDictType) || PyAnyDict_Check(right))) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    PyObject *result = PyObject_CallOneArg((PyObject *)Py_TYPE(left), left);
    if (result != NULL && update_from_object(result, right) < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static PyObject *
identity_reflected_union(PyObject *self, PyObject *other)
{
    Py_RETURN_NOTIMPLEMENTED;
}

static PyObject *
identity_ior(PyObject *self, PyObject *other)
{
    if (update_from_object(self, other) < 0) {
        return NULL;
    }
    return Py_NewRef(self);
}

static PyObject *
identity_table_sizeof(PyObject *op, PyObject *ignored)
{
    IdentityDictObject *self = (IdentityDictObject *)op;
    size_t size = (size_t)Py_TYPE(self)->tp_basicsize;
    if (self->ma_keys != NULL) {
        size += table_size(identity_index_bytes(self->ma_keys), table_capacity(self->ma_keys));
    }
    return PyLong_FromSize_t(size);
}

static PyMethodDef identity_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__copy__", identity_copy, METH_NOARGS, NULL},
    {"__reduce__", (PyCFunction)identity_reduce, METH_NOARGS, NULL},
    {"__sizeof__", identity_table_sizeof, METH_NOARGS, "Size of the object and its table in memory."},
    {"__reversed__", (PyCFunction)identity_reversed, METH_NOARGS, NULL},
    {"__ror__", identity_reflected_union, METH_O | METH_COEXIST, NULL},
    {"clear", identity_clear_method, METH_NOARGS, NULL},
    {"copy", identity_copy, METH_NOARGS, NULL},
    {"fromkeys", identity_fromkeys, METH_VARARGS | METH_CLASS, NULL},
    {"get", identity_get, METH_VARARGS, NULL},
    {"items", (PyCFunction)identity_items, METH_NOARGS, NULL},
    {"keys", (PyCFunction)identity_keys, METH_NOARGS, NULL},
    {"pop", identity_pop, METH_VARARGS, NULL},
    {"popitem", identity_popitem, METH_NOARGS, NULL},
    {"setdefault", identity_setdefault, METH_VARARGS, NULL},
    {"update", (PyCFunction)(void(*)(void))identity_update, METH_VARARGS | METH_KEYWORDS, NULL},
    {"values", (PyCFunction)identity_values, METH_NOARGS, NULL},
    {NULL},
};

static PyMappingMethods identity_mapping = {
    .mp_length = identity_length,
    .mp_subscript = identity_subscript,
    .mp_ass_subscript = identity_ass_subscript,
};

static PySequenceMethods identity_sequence = {
    .sq_contains = identity_table_contains,
};

static PyNumberMethods identity_number = {
    .nb_or = identity_or,
    .nb_inplace_or = identity_ior,
};

static PyTypeObject IdentityDictType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.IdentityDict",
    .tp_basicsize = sizeof(IdentityDictObject),
    .tp_dealloc = (destructor)identity_table_dealloc,
    .tp_repr = (reprfunc)identity_repr,
    .tp_as_number = &identity_number,
    .tp_as_sequence = &identity_sequence,
    .tp_as_mapping = &identity_mapping,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_BASETYPE,
    .tp_doc = "Mapping whose keys are compared by object identity.",
    .tp_traverse = (traverseproc)identity_table_traverse,
    .tp_clear = (inquiry)identity_table_clear,
    .tp_richcompare = identity_richcompare,
    .tp_iter = (getiterfunc)identity_iter,
    .tp_methods = identity_methods,
    .tp_init = identity_init,
    .tp_new = identity_new,
};

int identity_set_check_layout(void);
int identity_set_ready(PyObject *module, PyObject *abc);

static int
identity_dict_check_layout(void)
{
#define SAME_OFFSET(member) \
    (offsetof(IdentityDictObject, member) == offsetof(PyDictObject, member))
    if (sizeof(IdentityDictObject) != sizeof(PyDictObject) ||
        PyDict_Type.tp_basicsize != (Py_ssize_t)sizeof(IdentityDictObject) ||
        PyDict_Type.tp_itemsize != 0 ||
        !SAME_OFFSET(ob_base) || !SAME_OFFSET(ma_used) || !SAME_OFFSET(_ma_watcher_tag) ||
        !SAME_OFFSET(ma_keys) || !SAME_OFFSET(ma_values)) {
        PyErr_SetString(PyExc_ImportError, "IdentityDict layout differs from CPython dict");
        return -1;
    }
#undef SAME_OFFSET
    return 0;
}

static struct PyModuleDef identity_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_identity",
    .m_size = 0,
};

PyMODINIT_FUNC
PyInit__identity(void)
{
    if (identity_dict_check_layout() < 0 || identity_set_check_layout() < 0) {
        return NULL;
    }
    PyObject *module = PyModule_Create(&identity_module);
    if (module == NULL) {
        return NULL;
    }
    PyObject *abc = PyImport_ImportModule("collections.abc");
    if (abc == NULL || PyModule_AddType(module, &IdentityDictType) < 0 ||
        identity_views_ready(abc) < 0 || identity_set_ready(module, abc) < 0) {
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
