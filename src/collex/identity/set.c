/* Identity-based set storage adapted from CPython 3.15.2's Objects/setobject.c.
   See LICENSE.cpython for the upstream license. */
#include "dict.h"
#include "set.h"
#include <stddef.h>
#include <string.h>

#define LINEAR_PROBES 9
#define PERTURB_SHIFT 5

#define IDENTITY_SET_MINSIZE 8

typedef struct {
    PyObject_HEAD
    Py_ssize_t fill;
    Py_ssize_t used;
    Py_ssize_t mask;
    PyObject **table;
    Py_ssize_t finger;
    PyObject *smalltable[IDENTITY_SET_MINSIZE];
    PyObject *weakreflist;
} IdentitySetObject;

typedef struct {
    PyObject_HEAD
    IdentitySetObject *si_set;
    Py_ssize_t si_pos;
    Py_ssize_t len;
    Py_ssize_t si_used;
} IdentitySetIterator;

static PyObject deleted_key;

static int
idset_key_is_active(PyObject *key)
{
    return key != NULL && key != &deleted_key;
}

/* Return a borrowed slot. The table must not be resized during the scan. */
static inline PyObject **
idset_next(IdentitySetObject *self, Py_ssize_t *pos)
{
    while (*pos <= self->mask) {
        PyObject **slot = &self->table[(*pos)++];
        if (idset_key_is_active(*slot)) {
            return slot;
        }
    }
    return NULL;
}

static PyObject **
idset_find_slot(PyObject **table, size_t mask, PyObject *key, Py_hash_t hash, int insertion)
{
    size_t perturb = (size_t)hash;
    size_t i = perturb & mask;
    PyObject **dummy = NULL;

    for (;;) {
        size_t probes = i + LINEAR_PROBES <= mask ? LINEAR_PROBES : 0;
        PyObject **slot = &table[i];
        do {
            if (*slot == NULL) {
                return dummy == NULL ? slot : dummy;
            }
            if (*slot == key) {
                return slot;
            }
            if (insertion && *slot == &deleted_key && dummy == NULL) {
                dummy = slot;
            }
            ++slot;
        } while (probes-- != 0);
        perturb >>= PERTURB_SHIFT;
        i = (i * 5 + 1 + perturb) & mask;
    }
}

static void
idset_reset_table(IdentitySetObject *self)
{
    memset(self->smalltable, 0, sizeof(self->smalltable));
    self->table = self->smalltable;
    self->mask = IDENTITY_SET_MINSIZE - 1;
    self->used = self->fill = 0;
}

static int
idset_rebuild_table(IdentitySetObject *self, size_t minimum)
{
    size_t capacity = IDENTITY_SET_MINSIZE;
    while (minimum >= capacity) {
        if (capacity > (size_t)PY_SSIZE_T_MAX / sizeof(PyObject *) / 2) {
            PyErr_NoMemory();
            return -1;
        }
        capacity *= 2;
    }

    PyObject *small[IDENTITY_SET_MINSIZE] = {NULL};
    PyObject **fresh = small;
    if (capacity > IDENTITY_SET_MINSIZE) {
        fresh = PyMem_Calloc(capacity, sizeof(*fresh));
        if (fresh == NULL) {
            PyErr_NoMemory();
            return -1;
        }
    }

    PyObject **old = self->table;
    for (Py_ssize_t i = 0; i <= self->mask; ++i) {
        if (idset_key_is_active(old[i])) {
            PyObject **slot = idset_find_slot(fresh, capacity - 1, old[i], Py_HashPointer(old[i]), 1);
            *slot = old[i];
        }
    }
    if (old != self->smalltable) {
        PyMem_Free(old);
    }
    if (fresh == small) {
        memcpy(self->smalltable, small, sizeof(small));
        fresh = self->smalltable;
    }
    self->table = fresh;
    self->mask = (Py_ssize_t)capacity - 1;
    self->fill = self->used;
    return 0;
}

static int
idset_table_add_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    PyObject **slot = idset_find_slot(self->table, (size_t)self->mask, key, hash, 1);
    if (*slot == key) {
        return 0;
    }

    /* Keep room for an unsuccessful probe, including deleted slots. */
    if (*slot == NULL && ((size_t)self->fill + 1) * 5 >= (size_t)self->mask * 3) {
        size_t multiplier = self->used > 50000 ? 2 : 4;
        if (idset_rebuild_table(self, ((size_t)self->used + 1) * multiplier) < 0) {
            return -1;
        }
        slot = idset_find_slot(self->table, (size_t)self->mask, key, hash, 1);
    }
    if (*slot == NULL) {
        ++self->fill;
    }
    *slot = Py_NewRef(key);
    ++self->used;
    return 0;
}

static int
idset_table_add(IdentitySetObject *self, PyObject *key)
{
    return idset_table_add_hashed(self, key, Py_HashPointer(key));
}

static int
idset_table_contains_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    return idset_find_slot(self->table, (size_t)self->mask, key, hash, 0)[0] == key;
}

static int
idset_table_contains(PyObject *op, PyObject *key)
{
    return idset_table_contains_hashed((IdentitySetObject *)op, key, Py_HashPointer(key));
}

static void
idset_discard_slot(IdentitySetObject *self, PyObject **slot)
{
    PyObject *key = *slot;
    *slot = &deleted_key;
    --self->used;
    Py_DECREF(key);
}

static int
idset_table_discard_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    PyObject **slot = idset_find_slot(self->table, (size_t)self->mask, key, hash, 0);
    if (*slot != key) {
        return 0;
    }
    idset_discard_slot(self, slot);
    return 1;
}

static int
idset_table_discard(IdentitySetObject *self, PyObject *key)
{
    return idset_table_discard_hashed(self, key, Py_HashPointer(key));
}

static int
idset_table_remove(IdentitySetObject *self, PyObject *key)
{
    if (idset_table_discard(self, key)) {
        return 0;
    }
    PyObject *args = PyTuple_Pack(1, key);
    if (args != NULL) {
        PyErr_SetObject(PyExc_KeyError, args);
        Py_DECREF(args);
    }
    return -1;
}

static PyObject *
idset_table_pop(IdentitySetObject *self)
{
    if (self->used == 0) {
        PyErr_SetString(PyExc_KeyError, "pop from an empty set");
        return NULL;
    }
    Py_ssize_t i = self->finger & self->mask;
    while (!idset_key_is_active(self->table[i])) {
        i = (i + 1) & self->mask;
    }
    PyObject *key = self->table[i];
    self->table[i] = &deleted_key;
    self->finger = i + 1;
    --self->used;
    return key;
}

/* Both tables are owned by IdentitySet operands. Probing and retaining keys
   here cannot invoke Python, so no iterator or temporary key reference is needed. */
static int
idset_table_merge(IdentitySetObject *dest, IdentitySetObject *source)
{
    if (dest == source || source->used == 0) {
        return 0;
    }
    size_t fill = (size_t)dest->fill + (size_t)source->used;
    if (fill * 5 >= (size_t)dest->mask * 3) {
        size_t used = (size_t)dest->used + (size_t)source->used;
        if (idset_rebuild_table(dest, used * 2) < 0) {
            return -1;
        }
    }
    if (dest->fill == 0 && dest->mask == source->mask && source->fill == source->used) {
        for (Py_ssize_t i = 0; i <= source->mask; ++i) {
            PyObject *entry = source->table[i];
            if (entry != NULL) {
                Py_INCREF(entry);
                dest->table[i] = entry;
            }
        }
        dest->fill = source->fill;
        dest->used = source->used;
        return 0;
    }
    Py_ssize_t pos = 0;
    PyObject **slot;
    while ((slot = idset_next(source, &pos)) != NULL) {
        if (idset_table_add(dest, *slot) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
idset_table_traverse(IdentitySetObject *self, visitproc visit, void *arg)
{
    Py_ssize_t pos = 0;
    PyObject **slot;
    while ((slot = idset_next(self, &pos)) != NULL) {
        Py_VISIT(*slot);
    }
    return 0;
}

static int
idset_table_clear(IdentitySetObject *self)
{
    PyObject *small[IDENTITY_SET_MINSIZE];
    PyObject **old = self->table;
    int allocated = old != self->smalltable;
    Py_ssize_t used = self->used;
    if (!allocated && used != 0) {
        memcpy(small, old, sizeof(small));
        old = small;
    }

    idset_reset_table(self);
    for (PyObject **entry = old; used != 0; ++entry) {
        if (idset_key_is_active(*entry)) {
            --used;
            Py_DECREF(*entry);
        }
    }
    if (allocated) {
        PyMem_Free(old);
    }
    return 0;
}

static void
idset_table_dealloc(IdentitySetObject *self)
{
    PyObject_GC_UnTrack(self);
    if (self->weakreflist != NULL) {
        PyObject_ClearWeakRefs((PyObject *)self);
    }
    idset_table_clear(self);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *
idset_table_sizeof(PyObject *object, PyObject *ignored)
{
    IdentitySetObject *self = (IdentitySetObject *)object;
    size_t size = (size_t)Py_TYPE(object)->tp_basicsize;
    if (self->table != self->smalltable) {
        size += ((size_t)self->mask + 1) * sizeof(PyObject *);
    }
    return PyLong_FromSize_t(size);
}


static PyTypeObject IdentitySetType;

static int
idset_check(PyObject *op)
{
    return PyObject_TypeCheck(op, &IdentitySetType);
}

static PyObject *
idset_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    IdentitySetObject *self = (IdentitySetObject *)type->tp_alloc(type, 0);
    if (self != NULL) {
        idset_reset_table(self);
    }
    return (PyObject *)self;
}

static IdentitySetObject *
idset_new_empty(void)
{
    return (IdentitySetObject *)idset_new(&IdentitySetType, NULL, NULL);
}

static PyObject *idset_iter(IdentitySetObject *self);
static int idset_update_from(IdentitySetObject *self, PyObject *source);

static PyObject *
idset_operand_iter(PyObject *source)
{
    if (idset_check(source)) {
        return idset_iter((IdentitySetObject *)source);
    }
    if (PyAnySet_Check(source)) {
        return PySet_Type.tp_iter(source);
    }
    return PyObject_GetIter(source);
}

static int
idset_init(PyObject *op, PyObject *args, PyObject *kwargs)
{
    if (kwargs != NULL && PyDict_Size(kwargs) != 0) {
        PyErr_SetString(PyExc_TypeError, "IdentitySet takes no keyword arguments");
        return -1;
    }
    PyObject *iterable = NULL;
    if (!PyArg_UnpackTuple(args, "IdentitySet", 0, 1, &iterable)) {
        return -1;
    }
    IdentitySetObject *self = (IdentitySetObject *)op;
    idset_table_clear(self);
    return iterable == NULL ? 0 : idset_update_from(self, iterable);
}

static PyObject *
idset_copy(IdentitySetObject *self, PyObject *ignored)
{
    IdentitySetObject *result = idset_new_empty();
    if (result != NULL && idset_table_merge(result, self) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static IdentitySetObject *
idset_from_operand(PyObject *other)
{
    if (idset_check(other)) {
        return (IdentitySetObject *)Py_NewRef(other);
    }
    IdentitySetObject *result = idset_new_empty();
    if (result != NULL && idset_update_from(result, other) < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static int
idset_operator_accepts(PyObject *other)
{
    return idset_check(other) || iddict_keys_check(other) || PyAnySet_Check(other);
}

static PyObject *
idset_add(IdentitySetObject *self, PyObject *key)
{
    if (idset_table_add(self, key) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
idset_discard(IdentitySetObject *self, PyObject *key)
{
    idset_table_discard(self, key);
    Py_RETURN_NONE;
}

static PyObject *
idset_remove(IdentitySetObject *self, PyObject *key)
{
    if (idset_table_remove(self, key) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
idset_clear(IdentitySetObject *self, PyObject *ignored)
{
    idset_table_clear(self);
    Py_RETURN_NONE;
}

static PyObject *
idset_pop(IdentitySetObject *self, PyObject *ignored)
{
    return idset_table_pop(self);
}

static PyObject *
idset_update(IdentitySetObject *self, PyObject *args)
{
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    for (Py_ssize_t i = 0; i < n; ++i) {
        if (idset_update_from(self, PyTuple_GET_ITEM(args, i)) < 0) {
            return NULL;
        }
    }
    Py_RETURN_NONE;
}

static int
idset_add_matching(IdentitySetObject *result, IdentitySetObject *source,
             IdentitySetObject *other, int include_matches)
{
    if (source->used == 0) {
        return 0;
    }
    Py_ssize_t pos = 0;
    PyObject **slot;
    while ((slot = idset_next(source, &pos)) != NULL) {
        PyObject *key = *slot;
        Py_hash_t hash = Py_HashPointer(key);
        if (idset_table_contains_hashed(other, key, hash) == include_matches &&
            idset_table_add_hashed(result, key, hash) < 0) {
            return -1;
        }
    }
    return 0;
}

static IdentitySetObject *
idset_combine(IdentitySetObject *left, IdentitySetObject *right,
            enum idset_operation operation)
{
    if (operation == IDSET_OP_UNION) {
        IdentitySetObject *result = (IdentitySetObject *)idset_copy(left, NULL);
        if (result != NULL && idset_table_merge(result, right) < 0) {
            Py_CLEAR(result);
        }
        return result;
    }

    if (operation == IDSET_OP_INTERSECTION && left->mask > right->mask) {
        IdentitySetObject *swap = left;
        left = right;
        right = swap;
    }
    IdentitySetObject *result = idset_new_empty();
    if (result == NULL) {
        return NULL;
    }
    if (idset_add_matching(result, left, right, operation == IDSET_OP_INTERSECTION) < 0 ||
        (operation == IDSET_OP_SYMMETRIC_DIFFERENCE && idset_add_matching(result, right, left, 0) < 0)) {
        Py_CLEAR(result);
    }
    return result;
}

static int
idset_identity_operand(PyObject *op)
{
    return idset_check(op) || iddict_keys_check(op);
}

static Py_ssize_t
idset_identity_size(PyObject *op)
{
    if (idset_check(op)) {
        return ((IdentitySetObject *)op)->used;
    }
    IdentityDictObject *mapping = iddict_keys_mapping(op);
    return mapping == NULL ? 0 : mapping->ma_used;
}

static Py_ssize_t
idset_identity_scan_size(PyObject *op)
{
    if (idset_check(op)) {
        IdentitySetObject *set = (IdentitySetObject *)op;
        return set->used == 0 ? 0 : set->mask + 1;
    }
    IdentityDictObject *mapping = iddict_keys_mapping(op);
    return mapping == NULL || mapping->ma_used == 0 ? 0 : mapping->ma_keys->dk_nentries;
}

/* Exact keys views expose the owning identity table without Python dispatch. */
static IdentityDictKeysObject *
idset_view_keys(PyObject *op)
{
    IdentityDictObject *mapping = iddict_keys_mapping(op);
    return mapping == NULL || mapping->ma_used == 0 ? NULL : mapping->ma_keys;
}

static int
idset_update_from(IdentitySetObject *self, PyObject *source)
{
    if (idset_check(source)) {
        return idset_table_merge(self, (IdentitySetObject *)source);
    }
    if (iddict_keys_check(source)) {
        IdentityDictObject *mapping = iddict_keys_mapping(source);
        if (mapping == NULL || mapping->ma_used == 0) {
            return 0;
        }
        if (self->fill == 0) {
            /* The final size is known for an empty table. Reserve below the
               usual growth threshold using the live count, not entry slots. */
            size_t used = (size_t)mapping->ma_used;
            if (used > SIZE_MAX / 5) {
                PyErr_NoMemory();
                return -1;
            }
            if (used * 5 >= (size_t)self->mask * 3 &&
                idset_rebuild_table(self, used * 5 / 3 + 1) < 0) {
                return -1;
            }
        }
        IdentityDictKeysObject *keys = mapping->ma_keys;
        IdentityDictEntry *entries = iddict_entries(keys);
        for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
            PyObject *key = entries[i].me_key;
            if (key != NULL && idset_table_add(self, key) < 0) {
                return -1;
            }
        }
        return 0;
    }
    PyObject *it = idset_operand_iter(source);
    if (it == NULL) {
        return -1;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        status = idset_table_add(self, key);
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(it);
    return status;
}

/* Both operands use identity semantics and at least one is a keys view. */
static int
idset_add_matching_view(IdentitySetObject *result, PyObject *source,
                        PyObject *other, int include_matches)
{
    if (idset_check(source)) {
        IdentitySetObject *set = (IdentitySetObject *)source;
        if (set->used == 0) {
            return 0;
        }
        /* Set/set operations already use idset_combine(). */
        IdentityDictObject *mapping = iddict_keys_mapping(other);
        Py_ssize_t pos = 0;
        PyObject **slot;
        while ((slot = idset_next(set, &pos)) != NULL) {
            PyObject *key = *slot;
            if (iddict_contains_key(mapping, key) == include_matches &&
                idset_table_add(result, key) < 0) {
                return -1;
            }
        }
    }
    else {
        IdentityDictKeysObject *keys = idset_view_keys(source);
        if (keys == NULL) {
            return 0;
        }
        int other_is_set = idset_check(other);
        IdentityDictObject *mapping = other_is_set ? NULL : iddict_keys_mapping(other);
        IdentityDictEntry *entries = iddict_entries(keys);
        for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
            PyObject *key = entries[i].me_key;
            if (key == NULL) {
                continue;
            }
            int found = other_is_set ? idset_table_contains(other, key) :
                                       iddict_contains_key(mapping, key);
            if (found == include_matches && idset_table_add(result, key) < 0) {
                return -1;
            }
        }
    }
    return 0;
}

static IdentitySetObject *
idset_select_identity(PyObject *source, PyObject *other, int include_matches)
{
    IdentitySetObject *result = idset_new_empty();
    if (result != NULL && idset_add_matching_view(result, source, other, include_matches) < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
idset_symmetric_difference_views(PyObject *left, PyObject *right)
{
    IdentitySetObject *result = idset_new_empty();
    if (result != NULL &&
        (idset_add_matching_view(result, left, right, 0) < 0 ||
         idset_add_matching_view(result, right, left, 0) < 0)) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
idset_intersection_one(PyObject *container, PyObject *iterable)
{
    if (idset_identity_operand(iterable)) {
        if (idset_identity_size(container) == 0 || idset_identity_size(iterable) == 0) {
            return idset_new_empty();
        }
        if (idset_check(container) && idset_check(iterable)) {
            IdentitySetObject *a = (IdentitySetObject *)container;
            IdentitySetObject *b = (IdentitySetObject *)iterable;
            return a == b ? (IdentitySetObject *)idset_copy(a, NULL) :
                            idset_combine(a, b, IDSET_OP_INTERSECTION);
        }
        if (idset_identity_scan_size(container) < idset_identity_scan_size(iterable)) {
            return idset_select_identity(container, iterable, 1);
        }
        return idset_select_identity(iterable, container, 1);
    }
    if (PyAnySet_Check(iterable) &&
        (idset_identity_size(container) == 0 || PySet_GET_SIZE(iterable) == 0)) {
        return idset_new_empty();
    }

    PyObject *it = idset_operand_iter(iterable);
    if (it == NULL) {
        return NULL;
    }
    IdentitySetObject *result = idset_new_empty();
    if (result == NULL) {
        Py_DECREF(it);
        return NULL;
    }
    int container_is_set = idset_check(container);
    IdentityDictObject *mapping = container_is_set ? NULL : iddict_keys_mapping(container);
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        int found = container_is_set ? idset_table_contains(container, key) :
                                       iddict_contains_key(mapping, key);
        status = found ? idset_table_add(result, key) : 0;
        Py_DECREF(key);
        if (status < 0 || (found && result->used >= idset_identity_size(container))) {
            break;
        }
    }
    Py_DECREF(it);
    if (status < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
idset_intersect_all(IdentitySetObject *self, PyObject *args)
{
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    if (n == 0) {
        return (IdentitySetObject *)idset_copy(self, NULL);
    }
    IdentitySetObject *result = (IdentitySetObject *)Py_NewRef(self);
    for (Py_ssize_t i = 0; i < n; ++i) {
        IdentitySetObject *next = idset_intersection_one((PyObject *)result,
                                                       PyTuple_GET_ITEM(args, i));
        Py_DECREF(result);
        result = next;
        if (result == NULL) {
            return NULL;
        }
    }
    return result;
}

static int
idset_discard_from_iterable(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        return idset_table_clear(self);
    }
    if (idset_identity_operand(other)) {
        if (self->used == 0 || idset_identity_size(other) == 0) {
            return 0;
        }
        /* A removed key remains owned by right. Its decref cannot reenter
           Python while either table is being scanned. */
        if (idset_identity_scan_size(other) > self->mask + 1) {
            int other_is_set = idset_check(other);
            IdentityDictObject *mapping = other_is_set ? NULL : iddict_keys_mapping(other);
            Py_ssize_t pos = 0;
            PyObject **slot;
            while ((slot = idset_next(self, &pos)) != NULL) {
                PyObject *key = *slot;
                int found = other_is_set ? idset_table_contains(other, key) :
                                           iddict_contains_key(mapping, key);
                if (found) {
                    idset_discard_slot(self, slot);
                }
            }
        }
        else if (idset_check(other)) {
            IdentitySetObject *set = (IdentitySetObject *)other;
            Py_ssize_t pos = 0;
            PyObject **slot;
            while ((slot = idset_next(set, &pos)) != NULL) {
                idset_table_discard(self, *slot);
            }
        }
        else {
            IdentityDictKeysObject *keys = idset_view_keys(other);
            IdentityDictEntry *entries = iddict_entries(keys);
            for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
                PyObject *key = entries[i].me_key;
                if (key != NULL) {
                    idset_table_discard(self, key);
                }
            }
        }
    }
    else {
        PyObject *it = idset_operand_iter(other);
        if (it == NULL) {
            return -1;
        }
        PyObject *key;
        int status;
        while ((status = PyIter_NextItem(it, &key)) > 0) {
            idset_table_discard(self, key);
            Py_DECREF(key);
        }
        Py_DECREF(it);
        if (status < 0) {
            return -1;
        }
    }
    if (self->fill - self->used > self->mask / 4) {
        size_t multiplier = self->used > 50000 ? 2 : 4;
        return idset_rebuild_table(self, (size_t)self->used * multiplier);
    }
    return 0;
}

static int
idset_discard_all(IdentitySetObject *self, PyObject *args)
{
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    for (Py_ssize_t i = 0; i < n; ++i) {
        if (idset_discard_from_iterable(self, PyTuple_GET_ITEM(args, i)) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
idset_identity_all(PyObject *source, PyObject *other, int expected)
{
    int other_is_set = idset_check(other);
    IdentityDictObject *mapping = other_is_set ? NULL : iddict_keys_mapping(other);
    if (idset_check(source)) {
        IdentitySetObject *set = (IdentitySetObject *)source;
        if (set->used == 0) {
            return 1;
        }
        Py_ssize_t pos = 0;
        PyObject **slot;
        while ((slot = idset_next(set, &pos)) != NULL) {
            PyObject *key = *slot;
            int found = other_is_set ? idset_table_contains(other, key) :
                                       iddict_contains_key(mapping, key);
            if (found != expected) {
                return 0;
            }
        }
    }
    else {
        IdentityDictKeysObject *keys = idset_view_keys(source);
        if (keys == NULL) {
            return 1;
        }
        IdentityDictEntry *entries = iddict_entries(keys);
        for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
            PyObject *key = entries[i].me_key;
            if (key != NULL) {
                int found = other_is_set ? idset_table_contains(other, key) :
                                           iddict_contains_key(mapping, key);
                if (found != expected) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

/* Publish the replacement before releasing elements that may run finalizers. */
static void
idset_replace_contents(IdentitySetObject *self, IdentitySetObject *replacement)
{
    IdentitySetObject *left = self;
    IdentitySetObject *right = replacement;
    PyObject **left_table = left->table;
    PyObject **right_table = right->table;
    int left_inline = left_table == left->smalltable;
    int right_inline = right_table == right->smalltable;
    PyObject *small[IDENTITY_SET_MINSIZE];

    if (left_inline) {
        memcpy(small, left_table, sizeof(small));
    }
    if (right_inline) {
        memcpy(left->smalltable, right_table, sizeof(small));
    }
    if (left_inline) {
        memcpy(right->smalltable, small, sizeof(small));
    }
    left->table = right_inline ? left->smalltable : right_table;
    right->table = left_inline ? right->smalltable : left_table;

    Py_ssize_t mask = left->mask, used = left->used, fill = left->fill;
    left->mask = right->mask;
    left->used = right->used;
    left->fill = right->fill;
    right->mask = mask;
    right->used = used;
    right->fill = fill;
}

static PyObject *
idset_finish_update(IdentitySetObject *self, IdentitySetObject *result)
{
    if (result == NULL) {
        return NULL;
    }
    idset_replace_contents(self, result);
    Py_DECREF(result);
    Py_RETURN_NONE;
}

static PyObject *
idset_symmetric_difference(IdentitySetObject *self, PyObject *other)
{
    return idset_iterable_binary((PyObject *)self, other, IDSET_OP_SYMMETRIC_DIFFERENCE);
}

static int
idset_toggle_key(IdentitySetObject *self, PyObject *key)
{
    Py_hash_t hash = Py_HashPointer(key);
    return idset_table_discard_hashed(self, key, hash) ? 0 :
           idset_table_add_hashed(self, key, hash);
}

/* The source owns all removed keys, so toggling cannot invoke finalizers. */
static int
idset_toggle_identity(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        return idset_table_clear(self);
    }
    size_t used = (size_t)self->used;
    size_t key_count = (size_t)idset_identity_size(other);
    if (key_count == 0) {
        return 0;
    }
    /* Most keys survive when the source is much larger than the result. */
    if (used < (key_count >> 2) && key_count <= SIZE_MAX / 2 - used &&
        idset_rebuild_table(self, (used + key_count) * 2) < 0) {
        return -1;
    }
    if (idset_check(other)) {
        IdentitySetObject *set = (IdentitySetObject *)other;
        Py_ssize_t pos = 0;
        PyObject **slot;
        while ((slot = idset_next(set, &pos)) != NULL) {
            if (idset_toggle_key(self, *slot) < 0) {
                return -1;
            }
        }
    }
    else {
        IdentityDictKeysObject *keys = idset_view_keys(other);
        IdentityDictEntry *entries = iddict_entries(keys);
        for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
            PyObject *key = entries[i].me_key;
            if (key != NULL && idset_toggle_key(self, key) < 0) {
                return -1;
            }
        }
    }
    return 0;
}

static PyObject *
idset_symmetric_difference_update(IdentitySetObject *self, PyObject *other)
{
    /* Consume arbitrary iterables before mutation and deduplicate their keys. */
    PyObject *source = idset_identity_operand(other) ? Py_NewRef(other) :
                       (PyObject *)idset_from_operand(other);
    if (source == NULL) {
        return NULL;
    }
    int status = idset_toggle_identity(self, source);
    Py_DECREF(source);
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
idset_issubset(IdentitySetObject *self, PyObject *other)
{
    if (idset_identity_operand(other)) {
        return idset_compare((PyObject *)self, other, Py_LE);
    }
    IdentitySetObject *matches = idset_intersection_one((PyObject *)self, other);
    if (matches == NULL) {
        return NULL;
    }
    int result = matches->used == self->used;
    Py_DECREF(matches);
    return PyBool_FromLong(result);
}

static PyObject *
idset_test_membership(PyObject *self, PyObject *it, int expected)
{
    if (it == NULL) {
        return NULL;
    }
    int self_is_set = idset_check(self);
    IdentityDictObject *mapping = self_is_set ? NULL : iddict_keys_mapping(self);
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        int found = self_is_set ? idset_table_contains(self, key) :
                                  iddict_contains_key(mapping, key);
        Py_DECREF(key);
        if (found != expected) {
            Py_DECREF(it);
            Py_RETURN_FALSE;
        }
    }
    Py_DECREF(it);
    return status < 0 ? NULL : Py_NewRef(Py_True);
}

static PyObject *
idset_issuperset(IdentitySetObject *self, PyObject *other)
{
    if (idset_identity_operand(other)) {
        return idset_compare((PyObject *)self, other, Py_GE);
    }
    return idset_test_membership((PyObject *)self, idset_operand_iter(other), 1);
}

PyObject *
idset_isdisjoint(PyObject *self, PyObject *other)
{
    if (self == other) {
        return PyBool_FromLong(idset_identity_size(self) == 0);
    }
    if (idset_identity_operand(other)) {
        if (idset_identity_scan_size(self) > idset_identity_scan_size(other)) {
            PyObject *swap = self;
            self = other;
            other = swap;
        }
        return PyBool_FromLong(idset_identity_all(self, other, 0));
    }
    return idset_test_membership(self, PyObject_GetIter(other), 0);
}

static PyObject *
idset_binary(PyObject *left, PyObject *right, enum idset_operation operation, int inplace)
{
    /* Decline reflected calls that would change the left operand's set semantics. */
    if (!idset_check(left) || !idset_operator_accepts(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }

    IdentitySetObject *self = (IdentitySetObject *)left;
    if (inplace) {
        PyObject *result;
        switch (operation) {
            case IDSET_OP_UNION:
                return idset_update_from(self, right) < 0 ? NULL : Py_NewRef(left);
            case IDSET_OP_DIFFERENCE:
                return idset_discard_from_iterable(self, right) < 0 ? NULL : Py_NewRef(left);
            case IDSET_OP_SYMMETRIC_DIFFERENCE:
                result = idset_symmetric_difference_update(self, right);
                break;
            case IDSET_OP_INTERSECTION:
                result = idset_finish_update(self, idset_intersection_one(left, right));
                break;
        }
        if (result == NULL) {
            return NULL;
        }
        Py_DECREF(result);
        return Py_NewRef(left);
    }
    return idset_iterable_binary(left, right, operation);
}

PyObject *
idset_iterable_binary(PyObject *left, PyObject *right, enum idset_operation operation)
{
    if (operation == IDSET_OP_INTERSECTION) {
        if (!idset_identity_operand(left)) {
            return (PyObject *)idset_intersection_one(right, left);
        }
        return (PyObject *)idset_intersection_one(left, right);
    }
    if (operation == IDSET_OP_SYMMETRIC_DIFFERENCE) {
        int left_is_view = iddict_keys_check(left);
        int right_is_view = iddict_keys_check(right);
        if ((left == right && idset_check(left)) ||
            (left_is_view && right_is_view &&
             iddict_keys_mapping(left) == iddict_keys_mapping(right))) {
            return (PyObject *)idset_new_empty();
        }
        if ((left_is_view && idset_identity_operand(right)) ||
            (right_is_view && idset_identity_operand(left))) {
            return (PyObject *)idset_symmetric_difference_views(left, right);
        }
    }
    if (idset_check(left) && idset_check(right)) {
        return (PyObject *)idset_combine((IdentitySetObject *)left,
                                        (IdentitySetObject *)right, operation);
    }
    if (operation == IDSET_OP_DIFFERENCE && idset_identity_operand(left) && idset_identity_operand(right)) {
        return (PyObject *)idset_select_identity(left, right, 0);
    }
    if (operation == IDSET_OP_UNION || operation == IDSET_OP_DIFFERENCE || iddict_keys_check(right)) {
        IdentitySetObject *result = idset_check(left) ?
            (IdentitySetObject *)idset_copy((IdentitySetObject *)left, NULL) :
            idset_from_operand(left);
        if (result == NULL) {
            return NULL;
        }
        int status;
        switch (operation) {
            case IDSET_OP_UNION:
                status = idset_update_from(result, right);
                break;
            case IDSET_OP_DIFFERENCE:
                status = idset_discard_from_iterable(result, right);
                break;
            default:
                status = idset_toggle_identity(result, right);
                break;
        }
        if (status < 0) {
            Py_CLEAR(result);
        }
        return (PyObject *)result;
    }
    IdentitySetObject *a = idset_from_operand(left);
    if (a == NULL) {
        return NULL;
    }
    IdentitySetObject *b = idset_from_operand(right);
    IdentitySetObject *result = b == NULL ? NULL : idset_combine(a, b, operation);
    Py_XDECREF(b);
    Py_DECREF(a);
    return (PyObject *)result;
}

PyObject *
idset_compare(PyObject *left, PyObject *right, int op)
{
    if (!idset_identity_operand(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    Py_ssize_t a = idset_identity_size(left);
    Py_ssize_t b = idset_identity_size(right);
    int result;
    switch (op) {
        case Py_EQ:
        case Py_NE:
            result = left == right ? 1 : a == b ? idset_identity_all(left, right, 1) : 0;
            if (op == Py_NE) {
                result = !result;
            }
            break;
        case Py_LT:
            result = a < b ? idset_identity_all(left, right, 1) : 0;
            break;
        case Py_LE:
            result = left == right ? 1 : a <= b ? idset_identity_all(left, right, 1) : 0;
            break;
        case Py_GT:
            result = a > b ? idset_identity_all(right, left, 1) : 0;
            break;
        case Py_GE:
            result = left == right ? 1 : a >= b ? idset_identity_all(right, left, 1) : 0;
            break;
        default:
            Py_RETURN_NOTIMPLEMENTED;
    }
    return PyBool_FromLong(result);
}

static Py_ssize_t
idset_length(PyObject *op)
{
    return ((IdentitySetObject *)op)->used;
}

static int
idset_iter_traverse(IdentitySetIterator *it, visitproc visit, void *arg)
{
    Py_VISIT(it->si_set);
    return 0;
}

static int
idset_iter_clear(IdentitySetIterator *it)
{
    Py_CLEAR(it->si_set);
    return 0;
}

static void
idset_iter_dealloc(IdentitySetIterator *it)
{
    PyObject_GC_UnTrack(it);
    idset_iter_clear(it);
    PyObject_GC_Del(it);
}

static PyObject *
idset_iter_next(IdentitySetIterator *it)
{
    IdentitySetObject *set = it->si_set;
    if (set == NULL) {
        return NULL;
    }
    if (set->used != it->si_used) {
        it->si_used = -1;
        PyErr_SetString(PyExc_RuntimeError, "Set changed size during iteration");
        return NULL;
    }
    PyObject **slot = idset_next(set, &it->si_pos);
    if (slot != NULL) {
        --it->len;
        return Py_NewRef(*slot);
    }
    idset_iter_clear(it);
    return NULL;
}

static PyObject *
idset_iter_length_hint(IdentitySetIterator *it, PyObject *ignored)
{
    Py_ssize_t remaining = it->si_set != NULL && it->si_used == it->si_set->used ?
        it->len : 0;
    return PyLong_FromSsize_t(remaining);
}

static PyTypeObject IdentitySetIteratorType;

static PyObject *
idset_iter_reduce(IdentitySetIterator *it, PyObject *ignored)
{
    IdentitySetIterator *copy =
        PyObject_GC_New(IdentitySetIterator, &IdentitySetIteratorType);
    if (copy == NULL) {
        return NULL;
    }
    copy->si_set = (IdentitySetObject *)Py_XNewRef(it->si_set);
    copy->si_pos = it->si_pos;
    copy->len = it->len;
    copy->si_used = it->si_used;
    PyObject_GC_Track(copy);
    PyObject *items = PySequence_List((PyObject *)copy);
    Py_DECREF(copy);
    if (items == NULL) {
        return NULL;
    }
    PyObject *builtins = PyImport_ImportModule("builtins");
    PyObject *iter = builtins == NULL ? NULL : PyObject_GetAttrString(builtins, "iter");
    Py_XDECREF(builtins);
    if (iter == NULL) {
        Py_DECREF(items);
        return NULL;
    }
    return Py_BuildValue("N(N)", iter, items);
}

static PyMethodDef idset_iter_methods[] = {
    {"__length_hint__", (PyCFunction)idset_iter_length_hint, METH_NOARGS, NULL},
    {"__reduce__", (PyCFunction)idset_iter_reduce, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject IdentitySetIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.idset_iterator",
    .tp_basicsize = sizeof(IdentitySetIterator),
    .tp_dealloc = (destructor)idset_iter_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)idset_iter_traverse,
    .tp_clear = (inquiry)idset_iter_clear,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = (iternextfunc)idset_iter_next,
    .tp_methods = idset_iter_methods,
};

static PyObject *
idset_iter(IdentitySetObject *self)
{
    IdentitySetIterator *it = PyObject_GC_New(IdentitySetIterator, &IdentitySetIteratorType);
    if (it == NULL) {
        return NULL;
    }
    it->si_set = (IdentitySetObject *)Py_NewRef(self);
    it->si_pos = 0;
    it->len = self->used;
    it->si_used = self->used;
    PyObject_GC_Track(it);
    return (PyObject *)it;
}

static PyObject *
idset_repr_items(IdentitySetObject *self)
{
    Py_ssize_t used = self->used;
    PyObject *items = PyList_New(used);
    if (items == NULL) {
        return NULL;
    }
    if (used != self->used) {
        Py_DECREF(items);
        PyErr_SetString(PyExc_RuntimeError, "Set changed size during repr");
        return NULL;
    }
    Py_ssize_t index = 0;
    Py_ssize_t pos = 0;
    PyObject **slot;
    while ((slot = idset_next(self, &pos)) != NULL) {
        PyList_SET_ITEM(items, index++, Py_NewRef(*slot));
    }
    return items;
}

static PyObject *
idset_repr(IdentitySetObject *self)
{
    PyObject *op = (PyObject *)self;
    int entered = Py_ReprEnter(op);
    if (entered < 0) {
        return NULL;
    }
    PyObject *name = PyType_GetName(Py_TYPE(self));
    PyObject *result = NULL;
    if (name != NULL) {
        if (entered) {
            result = PyUnicode_FromFormat("%U(...)", name);
        }
        else if (self->used == 0) {
            result = PyUnicode_FromFormat("%U()", name);
        }
        else {
            PyObject *items = idset_repr_items(self);
            PyObject *list_repr = items == NULL ? NULL : PyObject_Repr(items);
            Py_XDECREF(items);
            PyObject *contents = list_repr == NULL ? NULL :
                PyUnicode_Substring(list_repr, 1, PyUnicode_GET_LENGTH(list_repr) - 1);
            Py_XDECREF(list_repr);
            if (contents != NULL) {
                result = PyUnicode_FromFormat("%U({%U})", name, contents);
                Py_DECREF(contents);
            }
        }
        Py_DECREF(name);
    }
    if (!entered) {
        Py_ReprLeave(op);
    }
    return result;
}

static PyObject *
idset_reduce(PyObject *self, PyObject *ignored)
{
    PyObject *items = PySequence_List(self);
    if (items == NULL) {
        return NULL;
    }
    PyObject *state = PyObject_CallMethod(self, "__getstate__", NULL);
    if (state == NULL) {
        Py_DECREF(items);
        return NULL;
    }

    /* A self-member needs the receiver memoized before the items are restored. */
    int recursive = 0;
    for (Py_ssize_t i = 0; i < PyList_GET_SIZE(items); ++i) {
        if (PyList_GET_ITEM(items, i) == self) {
            recursive = 1;
            break;
        }
    }
    PyObject *args;
    if (recursive) {
        args = PyTuple_New(0);
        PyObject *recursive_state = PyTuple_Pack(3, Py_None, items, state);
        Py_SETREF(state, recursive_state);
    }
    else {
        args = PyTuple_Pack(1, items);
    }
    Py_DECREF(items);
    PyObject *result = args == NULL || state == NULL ? NULL :
        PyTuple_Pack(3, Py_TYPE(self), args, state);
    Py_XDECREF(args);
    Py_XDECREF(state);
    return result;
}

static PyObject *
idset_setstate(PyObject *self, PyObject *state)
{
    PyObject *members = NULL, *attributes = state, *slots = Py_None;
    if (PyTuple_Check(state) && PyTuple_GET_SIZE(state) == 3 &&
        PyTuple_GET_ITEM(state, 0) == Py_None) {
        members = PyTuple_GET_ITEM(state, 1);
        attributes = PyTuple_GET_ITEM(state, 2);
    }
    if (PyTuple_Check(attributes) &&
        !PyArg_UnpackTuple(attributes, "__setstate__", 2, 2, &attributes, &slots)) {
        return NULL;
    }
    if (slots != Py_None && !PyDict_Check(slots)) {
        PyErr_SetString(PyExc_TypeError, "invalid slot state for IdentitySet");
        return NULL;
    }
    if ((members != NULL && idset_update_from((IdentitySetObject *)self, members) < 0) ||
        (attributes != Py_None && PyObject_SetAttrString(self, "__dict__", attributes) < 0)) {
        return NULL;
    }
    if (slots != Py_None) {
        PyObject *items = PyDict_Items(slots);
        if (items == NULL) {
            return NULL;
        }
        Py_ssize_t n = PyList_GET_SIZE(items);
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyObject *pair = PyList_GET_ITEM(items, i);
            if (PyObject_SetAttr(self, PyTuple_GET_ITEM(pair, 0), PyTuple_GET_ITEM(pair, 1)) < 0) {
                Py_DECREF(items);
                return NULL;
            }
        }
        Py_DECREF(items);
    }
    Py_RETURN_NONE;
}

static PyObject *
idset_union(IdentitySetObject *self, PyObject *args)
{
    IdentitySetObject *result = (IdentitySetObject *)idset_copy(self, NULL);
    if (result != NULL) {
        PyObject *updated = idset_update(result, args);
        if (updated == NULL) {
            Py_CLEAR(result);
        }
        Py_XDECREF(updated);
    }
    return (PyObject *)result;
}

static PyObject *
idset_intersection(IdentitySetObject *self, PyObject *args)
{
    return (PyObject *)idset_intersect_all(self, args);
}

static PyObject *
idset_intersection_update(IdentitySetObject *self, PyObject *args)
{
    return idset_finish_update(self, idset_intersect_all(self, args));
}

static PyObject *
idset_difference(IdentitySetObject *self, PyObject *args)
{
    if (PyTuple_GET_SIZE(args) == 1 && idset_identity_operand(PyTuple_GET_ITEM(args, 0))) {
        return idset_iterable_binary((PyObject *)self, PyTuple_GET_ITEM(args, 0), IDSET_OP_DIFFERENCE);
    }
    IdentitySetObject *result = (IdentitySetObject *)idset_copy(self, NULL);
    if (result != NULL && idset_discard_all(result, args) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static PyObject *
idset_difference_update(IdentitySetObject *self, PyObject *args)
{
    if (idset_discard_all(self, args) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}
static PyObject *
idset_union_operator(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_UNION, 0);
}

static PyObject *
idset_reflected_operator(PyObject *self, PyObject *other)
{
    Py_RETURN_NOTIMPLEMENTED;
}

static PyObject *
idset_union_operator_inplace(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_UNION, 1);
}

static PyObject *
idset_intersection_operator(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_INTERSECTION, 0);
}

static PyObject *
idset_intersection_operator_inplace(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_INTERSECTION, 1);
}

static PyObject *
idset_difference_operator(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_DIFFERENCE, 0);
}

static PyObject *
idset_difference_operator_inplace(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_DIFFERENCE, 1);
}

static PyObject *
idset_symmetric_difference_operator(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_SYMMETRIC_DIFFERENCE, 0);
}

static PyObject *
idset_symmetric_difference_operator_inplace(PyObject *left, PyObject *right)
{
    return idset_binary(left, right, IDSET_OP_SYMMETRIC_DIFFERENCE, 1);
}

static PyMethodDef idset_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__rand__", idset_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__reduce__", idset_reduce, METH_NOARGS, NULL},
    {"__ror__", idset_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__rsub__", idset_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__rxor__", idset_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__setstate__", idset_setstate, METH_O, NULL},
    {"__sizeof__", idset_table_sizeof, METH_NOARGS, "Size of the object and its table."},
    {"add", (PyCFunction)idset_add, METH_O, "Add an object by identity."},
    {"clear", (PyCFunction)idset_clear, METH_NOARGS, "Remove all objects."},
    {"copy", (PyCFunction)idset_copy, METH_NOARGS, "Return a shallow copy."},
    {"difference", (PyCFunction)idset_difference, METH_VARARGS, "Return the set difference."},
    {"difference_update", (PyCFunction)idset_difference_update, METH_VARARGS,
     "Remove objects present in any of the given iterables."},
    {"discard", (PyCFunction)idset_discard, METH_O, "Remove an object if present."},
    {"intersection", (PyCFunction)idset_intersection, METH_VARARGS, "Return the intersection."},
    {"intersection_update", (PyCFunction)idset_intersection_update, METH_VARARGS,
     "Keep objects present in all of the given iterables."},
    {"isdisjoint", (PyCFunction)idset_isdisjoint, METH_O, "Test whether the sets have no common objects."},
    {"issubset", (PyCFunction)idset_issubset, METH_O, "Test whether all objects are present in another iterable."},
    {"issuperset", (PyCFunction)idset_issuperset, METH_O, "Test whether all objects from another iterable are present."},
    {"pop", (PyCFunction)idset_pop, METH_NOARGS, "Remove and return an arbitrary object."},
    {"remove", (PyCFunction)idset_remove, METH_O, "Remove an object, raising KeyError if absent."},
    {"symmetric_difference", (PyCFunction)idset_symmetric_difference, METH_O,
     "Return objects present on exactly one side."},
    {"symmetric_difference_update", (PyCFunction)idset_symmetric_difference_update, METH_O,
     "Keep objects present on exactly one side."},
    {"union", (PyCFunction)idset_union, METH_VARARGS, "Return the union."},
    {"update", (PyCFunction)idset_update, METH_VARARGS, "Add all objects from the given iterables."},
    {NULL},
};

static PySequenceMethods idset_sequence = {
    .sq_length = idset_length,
    .sq_contains = idset_table_contains,
};

static PyNumberMethods idset_number = {
    .nb_subtract = idset_difference_operator,
    .nb_and = idset_intersection_operator,
    .nb_xor = idset_symmetric_difference_operator,
    .nb_or = idset_union_operator,
    .nb_inplace_subtract = idset_difference_operator_inplace,
    .nb_inplace_and = idset_intersection_operator_inplace,
    .nb_inplace_xor = idset_symmetric_difference_operator_inplace,
    .nb_inplace_or = idset_union_operator_inplace,
};

static PyTypeObject IdentitySetType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.IdentitySet",
    .tp_basicsize = sizeof(IdentitySetObject),
    .tp_dealloc = (destructor)idset_table_dealloc,
    .tp_repr = (reprfunc)idset_repr,
    .tp_as_number = &idset_number,
    .tp_as_sequence = &idset_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_BASETYPE,
    .tp_doc = "Mutable set whose objects are compared by identity.",
    .tp_traverse = (traverseproc)idset_table_traverse,
    .tp_clear = (inquiry)idset_table_clear,
    .tp_richcompare = idset_compare,
    .tp_iter = (getiterfunc)idset_iter,
    .tp_methods = idset_methods,
    .tp_init = idset_init,
    .tp_weaklistoffset = offsetof(IdentitySetObject, weakreflist),
    .tp_new = idset_new,
};

int
idset_ready(PyObject *module, PyObject *abc)
{
    if (PyType_Ready(&IdentitySetIteratorType) < 0 ||
        PyModule_AddType(module, &IdentitySetType) < 0) {
        return -1;
    }
    PyObject *base = PyObject_GetAttrString(abc, "MutableSet");
    if (base == NULL) {
        return -1;
    }
    PyObject *result = PyObject_CallMethod(base, "register", "O", &IdentitySetType);
    Py_DECREF(base);
    if (result == NULL) {
        return -1;
    }
    Py_DECREF(result);
    return 0;
}
