/* Identity-based set storage adapted from CPython 3.15.2's Objects/setobject.c.
   See LICENSE.cpython for the upstream license. */
#include "dict.h"
#include "set.h"
#include <stddef.h>
#include <string.h>

#define Py_BUILD_CORE
#include "internal/pycore_setobject.h"
#undef Py_BUILD_CORE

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

/* A pointer sentinel. The table never treats it as a Python reference. */
static PyObject deleted_key;

static int
idset_key_is_active(PyObject *key)
{
    return key != NULL && key != &deleted_key;
}

/* Return a borrowed slot. The caller keeps the table alive and prevents
   resize or clear while scanning. */
static inline PyObject **
idset_next(IdentitySetObject *self, Py_ssize_t *pos)
{
    Py_ssize_t i = *pos;
    Py_ssize_t mask = self->mask;
    PyObject **table = self->table;
    for (; i <= mask; ++i) {
        PyObject **slot = &table[i];
        if (idset_key_is_active(*slot)) {
            *pos = i + 1;
            return slot;
        }
    }
    *pos = i;
    return NULL;
}

static inline PyObject **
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
            if (insertion && dummy == NULL && *slot == &deleted_key) {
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

/* The key is absent and the table has no dummy slots. */
static inline PyObject **
idset_find_empty_slot(PyObject **table, size_t mask, Py_hash_t hash)
{
    size_t perturb = (size_t)hash;
    size_t i = perturb & mask;
    for (;;) {
        size_t probes = i + LINEAR_PROBES <= mask ? LINEAR_PROBES : 0;
        PyObject **slot = &table[i];
        do {
            if (*slot == NULL) {
                return slot;
            }
            ++slot;
        } while (probes-- != 0);
        perturb >>= PERTURB_SHIFT;
        i = (i * 5 + 1 + perturb) & mask;
    }
}

static int
idset_table_resize(IdentitySetObject *self, size_t minimum)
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
    Py_ssize_t pos = 0;
    PyObject **entry;
    while ((entry = idset_next(self, &pos)) != NULL) {
        PyObject *key = *entry;
        PyObject **slot = idset_find_empty_slot(fresh, capacity - 1, Py_HashPointer(key));
        *slot = key;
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

/* Reserve below the growth threshold for an unused table. */
static int
idset_reserve_for_used(IdentitySetObject *self, size_t used)
{
    if (used > SIZE_MAX / 5) {
        PyErr_NoMemory();
        return -1;
    }
    if (used * 5 >= (size_t)self->mask * 3) {
        return idset_table_resize(self, used * 5 / 3 + 1);
    }
    return 0;
}

static int
idset_reserve_symmetric_difference(IdentitySetObject *self, size_t left, size_t right)
{
    /* At most the smaller operand's members can cancel. */
    return idset_reserve_for_used(self, left >= right ? left - right : right - left);
}

/* slot points to NULL or a dummy in the current table. Resize invalidates it. */
static int
idset_insert_slot(IdentitySetObject *self, PyObject **slot, PyObject *key, Py_hash_t hash)
{
    /* Keep room for an unsuccessful probe, including deleted slots. */
    if (*slot == NULL && ((size_t)self->fill + 1) * 5 >= (size_t)self->mask * 3) {
        size_t multiplier = self->used > 50000 ? 2 : 4;
        if (idset_table_resize(self, ((size_t)self->used + 1) * multiplier) < 0) {
            return -1;
        }
        slot = idset_find_empty_slot(self->table, (size_t)self->mask, hash);
    }
    if (*slot == NULL) {
        ++self->fill;
    }
    *slot = Py_NewRef(key);
    ++self->used;
    return 0;
}

static int
idset_add_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    PyObject **slot = idset_find_slot(self->table, (size_t)self->mask, key, hash, 1);
    if (*slot == key) {
        return 0;
    }
    return idset_insert_slot(self, slot, key, hash);
}

static int
idset_add_key(IdentitySetObject *self, PyObject *key)
{
    return idset_add_hashed(self, key, Py_HashPointer(key));
}

static int
idset_contains_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    return idset_find_slot(self->table, (size_t)self->mask, key, hash, 0)[0] == key;
}

static int
idset_contains(PyObject *op, PyObject *key)
{
    int result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = idset_contains_hashed((IdentitySetObject *)op, key, Py_HashPointer(key));
    Py_END_CRITICAL_SECTION();
    return result;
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
idset_toggle_key(IdentitySetObject *self, PyObject *key)
{
    Py_hash_t hash = Py_HashPointer(key);
    PyObject **slot = idset_find_slot(self->table, (size_t)self->mask, key, hash, 1);
    if (*slot == key) {
        idset_discard_slot(self, slot);
        return 0;
    }
    return idset_insert_slot(self, slot, key, hash);
}

static int
idset_discard_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    PyObject **slot = idset_find_slot(self->table, (size_t)self->mask, key, hash, 0);
    if (*slot != key) {
        return 0;
    }
    idset_discard_slot(self, slot);
    return 1;
}

static int
idset_discard_key(IdentitySetObject *self, PyObject *key)
{
    return idset_discard_hashed(self, key, Py_HashPointer(key));
}

static int
idset_remove_key(IdentitySetObject *self, PyObject *key)
{
    if (idset_discard_key(self, key)) {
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
idset_pop_impl(IdentitySetObject *self)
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
idset_merge(IdentitySetObject *dest, IdentitySetObject *source)
{
    if (dest == source || source->used == 0) {
        return 0;
    }
    size_t fill = (size_t)dest->fill + (size_t)source->used;
    if (fill * 5 >= (size_t)dest->mask * 3) {
        size_t used = (size_t)dest->used + (size_t)source->used;
        if (idset_table_resize(dest, used * 2) < 0) {
            return -1;
        }
    }
    if (dest->fill == 0 && dest->mask == source->mask && source->fill == source->used) {
        /* Both layouts agree and there are no deleted slots to skip. */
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
        if (idset_add_key(dest, *slot) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
idset_traverse(IdentitySetObject *self, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(self));
    Py_ssize_t pos = 0;
    PyObject **slot;
    while ((slot = idset_next(self, &pos)) != NULL) {
        Py_VISIT(*slot);
    }
    return 0;
}

static int
idset_clear_internal(IdentitySetObject *self)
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
idset_dealloc(IdentitySetObject *self)
{
    PyTypeObject *type = Py_TYPE(self);
    PyObject_GC_UnTrack(self);
    if (self->weakreflist != NULL) {
        PyObject_ClearWeakRefs((PyObject *)self);
    }
    idset_clear_internal(self);
    type->tp_free((PyObject *)self);
    Py_DECREF(type);
}

static PyObject *
idset_sizeof_lock_held(PyObject *object, PyObject *Py_UNUSED(ignored))
{
    IdentitySetObject *self = (IdentitySetObject *)object;
    size_t size = (size_t)Py_TYPE(object)->tp_basicsize;
    if (self->table != self->smalltable) {
        size += ((size_t)self->mask + 1) * sizeof(PyObject *);
    }
    return PyLong_FromSize_t(size);
}

static PyObject *
idset_sizeof(PyObject *object, PyObject *ignored)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)object);
    result = idset_sizeof_lock_held(object, ignored);
    Py_END_CRITICAL_SECTION();
    return result;
}


static char idset_token;

static int
idset_check(PyObject *op)
{
    return PyType_GetBaseByToken(Py_TYPE(op), &idset_token, NULL) > 0;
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
idset_new_empty(PyObject *context)
{
    return (IdentitySetObject *)idset_new(identity_get_state(context)->set_type, NULL, NULL);
}

/* Swap table storage before releasing keys that may run finalizers. */
static void
idset_swap_bodies(IdentitySetObject *left, IdentitySetObject *right)
{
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

/* Consume a non-NULL result after publishing its table on self. */
static int
idset_finish_update(IdentitySetObject *self, IdentitySetObject *result)
{
    if (result == NULL) {
        return -1;
    }
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    idset_swap_bodies(self, result);
    Py_END_CRITICAL_SECTION();
    Py_DECREF(result);
    return 0;
}

static PyObject *idset_iter(IdentitySetObject *self);
static int idset_update_internal(IdentitySetObject *self, PyObject *iterable);
static int idset_difference_update_internal(IdentitySetObject *self, PyObject *other);
static int idset_toggle_setlike(IdentitySetObject *self, PyObject *other);

static PyObject *
idset_iterable_getiter(PyObject *iterable)
{
    if (idset_check(iterable)) {
        return idset_iter((IdentitySetObject *)iterable);
    }
    if (PyAnySet_Check(iterable)) {
        return PySet_Type.tp_iter(iterable);
    }
    return PyObject_GetIter(iterable);
}

static IdentitySetObject *
idset_copy_internal(IdentitySetObject *self)
{
    IdentitySetObject *result = idset_new_empty((PyObject *)self);
    if (result != NULL) {
        int status;
        Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
        status = idset_merge(result, self);
        Py_END_CRITICAL_SECTION();
        if (status < 0) {
            Py_CLEAR(result);
        }
    }
    return result;
}

/* Return a strong reference, possibly to the input IdentitySet itself. */
static IdentitySetObject *
idset_as_set(PyObject *iterable, PyObject *context)
{
    if (idset_check(iterable)) {
        return (IdentitySetObject *)Py_NewRef(iterable);
    }
    IdentitySetObject *result = idset_new_empty(context);
    if (result != NULL && idset_update_internal(result, iterable) < 0) {
        Py_CLEAR(result);
    }
    return result;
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
        if (idset_contains_hashed(other, key, hash) == include_matches &&
            idset_add_hashed(result, key, hash) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
idsetlike_check(PyObject *op)
{
    return idset_check(op) || iddictkeys_check(op);
}

/* A keys view's table is protected by its mapping's critical section. */
static PyObject *
idsetlike_owner(PyObject *op)
{
    IdentityDictObject *mapping = iddictkeys_check(op) ? iddictkeys_mapping(op) : NULL;
    return mapping == NULL ? op : (PyObject *)mapping;
}

static Py_ssize_t
idsetlike_size(PyObject *op)
{
    if (idset_check(op)) {
        return ((IdentitySetObject *)op)->used;
    }
    IdentityDictObject *mapping = iddictkeys_mapping(op);
    return mapping == NULL ? 0 : mapping->ma_used;
}

static Py_ssize_t
idsetlike_length(PyObject *op)
{
    Py_ssize_t result;
    Py_BEGIN_CRITICAL_SECTION(idsetlike_owner(op));
    result = idsetlike_size(op);
    Py_END_CRITICAL_SECTION();
    return result;
}

/* Count stored positions, including deleted slots. */
static Py_ssize_t
idsetlike_scan_size(PyObject *op)
{
    if (idset_check(op)) {
        IdentitySetObject *set = (IdentitySetObject *)op;
        return set->used == 0 ? 0 : set->mask + 1;
    }
    IdentityDictObject *mapping = iddictkeys_mapping(op);
    return mapping == NULL || mapping->ma_used == 0 ? 0 : mapping->ma_keys->dk_nentries;
}

/* Exact keys views expose the owning identity table without Python dispatch. */
static IdentityDictKeysObject *
iddictkeys_nonempty_table(PyObject *op)
{
    IdentityDictObject *mapping = iddictkeys_mapping(op);
    return mapping == NULL || mapping->ma_used == 0 ? NULL : mapping->ma_keys;
}

/* Both operands are native identity containers. Choose the scan before borrowing entries. */
static int
idsetlike_add_matching(IdentitySetObject *result, PyObject *source,
                       PyObject *other, int include_matches)
{
    if (idset_check(source)) {
        IdentitySetObject *set = (IdentitySetObject *)source;
        if (idset_check(other)) {
            return idset_add_matching(result, set, (IdentitySetObject *)other, include_matches);
        }
        if (set->used == 0) {
            return 0;
        }
        IdentityDictObject *mapping = iddictkeys_mapping(other);
        Py_ssize_t pos = 0;
        PyObject **slot;
        while ((slot = idset_next(set, &pos)) != NULL) {
            PyObject *key = *slot;
            if (iddict_contains_key_lock_held(mapping, key) == include_matches &&
                idset_add_key(result, key) < 0) {
                return -1;
            }
        }
    }
    else {
        IdentityDictKeysObject *keys = iddictkeys_nonempty_table(source);
        if (keys == NULL) {
            return 0;
        }
        int other_is_set = idset_check(other);
        IdentityDictObject *mapping = other_is_set ? NULL : iddictkeys_mapping(other);
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(keys, &pos)) != NULL) {
            PyObject *key = entry->me_key;
            int found = other_is_set ? idset_contains_hashed((IdentitySetObject *)other, key, Py_HashPointer(key)) :
                                       iddict_contains_key_lock_held(mapping, key);
            if (found == include_matches && idset_add_key(result, key) < 0) {
                return -1;
            }
        }
    }
    return 0;
}

static IdentitySetObject *
idsetlike_select_lock_held(PyObject *source, PyObject *other, int include_matches)
{
    IdentitySetObject *result = idset_new_empty(source);
    if (result != NULL && idsetlike_add_matching(result, source, other, include_matches) < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
idsetlike_select(PyObject *source, PyObject *other, int include_matches)
{
    IdentitySetObject *result;
    Py_BEGIN_CRITICAL_SECTION2(idsetlike_owner(source), idsetlike_owner(other));
    result = idsetlike_select_lock_held(source, other, include_matches);
    Py_END_CRITICAL_SECTION2();
    return result;
}

/* Shared set operations. */

PyObject *
idsetlike_union(PyObject *left, PyObject *right)
{
    IdentitySetObject *result = idset_check(left) ?
        idset_copy_internal((IdentitySetObject *)left) : idset_as_set(left, idsetlike_check(left) ? left : right);
    if (result != NULL && idset_update_internal(result, right) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static int
idsetlike_intersection_native_lock_held(IdentitySetObject *result, PyObject *left,
                                        PyObject *right)
{
    if (idsetlike_size(left) == 0 || idsetlike_size(right) == 0) {
        return 0;
    }
    if (idsetlike_scan_size(left) > idsetlike_scan_size(right)) {
        PyObject *swap = left;
        left = right;
        right = swap;
    }
    return idsetlike_add_matching(result, left, right, 1);
}

static PyObject *
idsetlike_intersection_native(PyObject *container, PyObject *iterable)
{
    IdentitySetObject *result = idset_new_empty(container);
    if (result == NULL) {
        return NULL;
    }
    int status;
    Py_BEGIN_CRITICAL_SECTION2(idsetlike_owner(container), idsetlike_owner(iterable));
    status = idsetlike_intersection_native_lock_held(result, container, iterable);
    Py_END_CRITICAL_SECTION2();
    if (status < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

/* Match the built-in set iteration order and pointer-identity membership.
   Both operands are locked and the result is still private. */
static int
idset_intersection_builtin_lock_held(IdentitySetObject *result, IdentitySetObject *self,
                                     PyObject *other)
{
    Py_ssize_t pos = 0;
    PyObject *key;
    Py_hash_t unused_hash;
    while (result->used < self->used && _PySet_NextEntry(other, &pos, &key, &unused_hash) > 0) {
        Py_hash_t hash = Py_HashPointer(key);
        if (idset_contains_hashed(self, key, hash) && idset_add_hashed(result, key, hash) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
idset_intersection_update_sets(IdentitySetObject *self, PyObject *other)
{
    PyObject *left = (PyObject *)self;
    IdentitySetObject *result = idset_new_empty(left);
    if (result == NULL) {
        return -1;
    }
    int native = idsetlike_check(other);
    int status;
    Py_BEGIN_CRITICAL_SECTION2(left, idsetlike_owner(other));
    status = native ? idsetlike_intersection_native_lock_held(result, left, other) :
                      idset_intersection_builtin_lock_held(result, self, other);
    if (status == 0) {
        idset_swap_bodies(self, result);
    }
    Py_END_CRITICAL_SECTION2();
    Py_DECREF(result);
    return status;
}

PyObject *
idsetlike_intersection(PyObject *container, PyObject *iterable)
{
    if (!idsetlike_check(container)) {
        PyObject *swap = container;
        container = iterable;
        iterable = swap;
    }
    if (idsetlike_check(iterable)) {
        return idsetlike_intersection_native(container, iterable);
    }
    if (PyAnySet_Check(iterable) &&
        (idsetlike_length(container) == 0 || PySet_Size(iterable) == 0)) {
        return (PyObject *)idset_new_empty(container);
    }

    PyObject *it = idset_iterable_getiter(iterable);
    if (it == NULL) {
        return NULL;
    }
    IdentitySetObject *result = idset_new_empty(container);
    if (result == NULL) {
        Py_DECREF(it);
        return NULL;
    }
    int container_is_set = idset_check(container);
    IdentityDictObject *mapping = container_is_set ? NULL : iddictkeys_mapping(container);
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        int found = container_is_set ? idset_contains(container, key) :
                                       iddict_contains_key(mapping, key);
        status = found ? idset_add_key(result, key) : 0;
        Py_DECREF(key);
        if (status < 0 || (found && result->used >= idsetlike_length(container))) {
            break;
        }
    }
    Py_DECREF(it);
    if (status < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

PyObject *
idsetlike_difference(PyObject *left, PyObject *right)
{
    if (idsetlike_check(left) && idsetlike_check(right)) {
        return (PyObject *)idsetlike_select(left, right, 0);
    }

    IdentitySetObject *result = idset_check(left) ?
        idset_copy_internal((IdentitySetObject *)left) : idset_as_set(left, idsetlike_check(left) ? left : right);
    if (result != NULL && idset_difference_update_internal(result, right) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static IdentitySetObject *
idsetlike_symmetric_difference_native_lock_held(PyObject *left, PyObject *right)
{
    IdentitySetObject *result = idset_new_empty(left);
    if (result != NULL &&
        (idset_reserve_symmetric_difference(result, (size_t)idsetlike_size(left),
                                            (size_t)idsetlike_size(right)) < 0 ||
         idsetlike_add_matching(result, left, right, 0) < 0 ||
         idsetlike_add_matching(result, right, left, 0) < 0)) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
idsetlike_symmetric_difference_native(PyObject *left, PyObject *right)
{
    IdentitySetObject *result;
    Py_BEGIN_CRITICAL_SECTION2(idsetlike_owner(left), idsetlike_owner(right));
    result = idsetlike_symmetric_difference_native_lock_held(left, right);
    Py_END_CRITICAL_SECTION2();
    return result;
}

PyObject *
idsetlike_symmetric_difference(PyObject *left, PyObject *right)
{
    int left_is_view = iddictkeys_check(left);
    int right_is_view = iddictkeys_check(right);
    if ((left == right && idset_check(left)) ||
        (left_is_view && right_is_view &&
         iddictkeys_mapping(left) == iddictkeys_mapping(right))) {
        return (PyObject *)idset_new_empty(left);
    }
    if ((left_is_view || idset_check(left)) && (right_is_view || idset_check(right))) {
        return (PyObject *)idsetlike_symmetric_difference_native(left, right);
    }
    if (right_is_view) {
        /* Read a reflected iterable before scanning the view. */
        IdentitySetObject *result = idset_as_set(left, idsetlike_check(left) ? left : right);
        if (result != NULL && idset_toggle_setlike(result, right) < 0) {
            Py_CLEAR(result);
        }
        return (PyObject *)result;
    }

    IdentitySetObject *a = idset_as_set(left, idsetlike_check(left) ? left : right);
    if (a == NULL) {
        return NULL;
    }
    IdentitySetObject *b = idset_as_set(right, (PyObject *)a);
    IdentitySetObject *result = b == NULL ? NULL :
        idsetlike_symmetric_difference_native((PyObject *)a, (PyObject *)b);
    Py_XDECREF(b);
    Py_DECREF(a);
    return (PyObject *)result;
}

static int
idsetlike_all_match(PyObject *source, PyObject *other, int expected_present)
{
    int other_is_set = idset_check(other);
    IdentityDictObject *mapping = other_is_set ? NULL : iddictkeys_mapping(other);
    if (idset_check(source)) {
        IdentitySetObject *set = (IdentitySetObject *)source;
        if (set->used == 0) {
            return 1;
        }
        Py_ssize_t pos = 0;
        PyObject **slot;
        while ((slot = idset_next(set, &pos)) != NULL) {
            PyObject *key = *slot;
            int found = other_is_set ? idset_contains_hashed((IdentitySetObject *)other, key, Py_HashPointer(key)) :
                                       iddict_contains_key_lock_held(mapping, key);
            if (found != expected_present) {
                return 0;
            }
        }
    }
    else {
        IdentityDictKeysObject *keys = iddictkeys_nonempty_table(source);
        if (keys == NULL) {
            return 1;
        }
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(keys, &pos)) != NULL) {
            PyObject *key = entry->me_key;
            int found = other_is_set ? idset_contains_hashed((IdentitySetObject *)other, key, Py_HashPointer(key)) :
                                       iddict_contains_key_lock_held(mapping, key);
            if (found != expected_present) {
                return 0;
            }
        }
    }
    return 1;
}

/* Consume the iterator reference, including on a short-circuit or error. */
static PyObject *
idsetlike_test_membership(PyObject *self, PyObject *it, int expected)
{
    if (it == NULL) {
        return NULL;
    }
    int self_is_set = idset_check(self);
    IdentityDictObject *mapping = self_is_set ? NULL : iddictkeys_mapping(self);
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        int found = self_is_set ? idset_contains(self, key) :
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
idsetlike_isdisjoint_native_lock_held(PyObject *self, PyObject *other)
{
    if (self == other) {
        return PyBool_FromLong(idsetlike_size(self) == 0);
    }
    if (idsetlike_scan_size(self) > idsetlike_scan_size(other)) {
        PyObject *swap = self;
        self = other;
        other = swap;
    }
    return PyBool_FromLong(idsetlike_all_match(self, other, 0));
}

static PyObject *
idsetlike_isdisjoint_native(PyObject *self, PyObject *other)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION2(idsetlike_owner(self), idsetlike_owner(other));
    result = idsetlike_isdisjoint_native_lock_held(self, other);
    Py_END_CRITICAL_SECTION2();
    return result;
}

PyObject *
idsetlike_isdisjoint(PyObject *self, PyObject *other)
{
    if (idsetlike_check(other)) {
        return idsetlike_isdisjoint_native(self, other);
    }
    return idsetlike_test_membership(self, PyObject_GetIter(other), 0);
}

static PyObject *
idsetlike_richcompare_lock_held(PyObject *left, PyObject *right, int op)
{
    Py_ssize_t a = idsetlike_size(left);
    Py_ssize_t b = idsetlike_size(right);
    int result;
    switch (op) {
        case Py_EQ:
        case Py_NE:
            result = left == right ? 1 : a == b ? idsetlike_all_match(left, right, 1) : 0;
            if (op == Py_NE) {
                result = !result;
            }
            break;
        case Py_LT:
            result = a < b ? idsetlike_all_match(left, right, 1) : 0;
            break;
        case Py_LE:
            result = left == right ? 1 : a <= b ? idsetlike_all_match(left, right, 1) : 0;
            break;
        case Py_GT:
            result = a > b ? idsetlike_all_match(right, left, 1) : 0;
            break;
        case Py_GE:
            result = left == right ? 1 : a >= b ? idsetlike_all_match(right, left, 1) : 0;
            break;
        default:
            Py_RETURN_NOTIMPLEMENTED;
    }
    return PyBool_FromLong(result);
}

PyObject *
idsetlike_richcompare(PyObject *left, PyObject *right, int op)
{
    if (!idsetlike_check(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION2(idsetlike_owner(left), idsetlike_owner(right));
    result = idsetlike_richcompare_lock_held(left, right, op);
    Py_END_CRITICAL_SECTION2();
    return result;
}

/* IdentitySet updates and multi-operand operations. */

static int
idset_update_internal_lock_held(IdentitySetObject *self, PyObject *iterable)
{
    if (idset_check(iterable)) {
        return idset_merge(self, (IdentitySetObject *)iterable);
    }
    if (iddictkeys_check(iterable)) {
        IdentityDictObject *mapping = iddictkeys_mapping(iterable);
        if (mapping == NULL || mapping->ma_used == 0) {
            return 0;
        }
        /* The live key count is the final size when the table is unused. */
        if (self->fill == 0 && idset_reserve_for_used(self, (size_t)mapping->ma_used) < 0) {
            return -1;
        }
        IdentityDictKeysObject *keys = mapping->ma_keys;
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(keys, &pos)) != NULL) {
            if (idset_add_key(self, entry->me_key) < 0) {
                return -1;
            }
        }
        return 0;
    }
#ifdef Py_GIL_DISABLED
    int is_list = 0;
#else
    int is_list = PyList_CheckExact(iterable);
#endif
    if (is_list || PyTuple_CheckExact(iterable)) {
        Py_ssize_t size = is_list ? PyList_GET_SIZE(iterable) : PyTuple_GET_SIZE(iterable);
        /* Native identity insertion does not run Python, so the items can stay borrowed. */
        for (Py_ssize_t i = 0; i < size; ++i) {
            PyObject *key = is_list ? PyList_GET_ITEM(iterable, i) : PyTuple_GET_ITEM(iterable, i);
            if (idset_add_key(self, key) < 0) {
                return -1;
            }
        }
        return 0;
    }
    PyObject *it = idset_iterable_getiter(iterable);
    if (it == NULL) {
        return -1;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(it, &key)) > 0) {
        status = idset_add_key(self, key);
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(it);
    return status;
}

static int
idset_update_internal(IdentitySetObject *self, PyObject *iterable)
{
    int result;
    if (idsetlike_check(iterable)) {
        Py_BEGIN_CRITICAL_SECTION2((PyObject *)self, idsetlike_owner(iterable));
        result = idset_update_internal_lock_held(self, iterable);
        Py_END_CRITICAL_SECTION2();
    }
    else {
        Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
        result = idset_update_internal_lock_held(self, iterable);
        Py_END_CRITICAL_SECTION();
    }
    return result;
}

static int
idset_update_multi(IdentitySetObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    for (Py_ssize_t i = 0; i < nargs; ++i) {
        if (idset_update_internal(self, args[i]) < 0) {
            return -1;
        }
    }
    return 0;
}

static IdentitySetObject *
idset_intersection_multi(IdentitySetObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    if (nargs == 0) {
        return idset_copy_internal(self);
    }
    IdentitySetObject *result = (IdentitySetObject *)Py_NewRef(self);
    for (Py_ssize_t i = 0; i < nargs; ++i) {
        IdentitySetObject *next =
            (IdentitySetObject *)idsetlike_intersection((PyObject *)result, args[i]);
        Py_DECREF(result);
        result = next;
        if (result == NULL) {
            return NULL;
        }
    }
    return result;
}

static int
idset_difference_update_internal_lock_held(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        return idset_clear_internal(self);
    }
    if (idsetlike_check(other)) {
        if (self->used == 0 || idsetlike_size(other) == 0) {
            return 0;
        }
        /* A removed key remains owned by right. Its decref cannot reenter
           Python while either table is being scanned. */
        if (idsetlike_scan_size(other) > self->mask + 1) {
            int other_is_set = idset_check(other);
            IdentityDictObject *mapping = other_is_set ? NULL : iddictkeys_mapping(other);
            Py_ssize_t pos = 0;
            PyObject **slot;
            while ((slot = idset_next(self, &pos)) != NULL) {
                PyObject *key = *slot;
                int found = other_is_set ? idset_contains_hashed((IdentitySetObject *)other, key, Py_HashPointer(key)) :
                                           iddict_contains_key_lock_held(mapping, key);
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
                idset_discard_key(self, *slot);
            }
        }
        else {
            IdentityDictKeysObject *keys = iddictkeys_nonempty_table(other);
            Py_ssize_t pos = 0;
            const IdentityDictEntry *entry;
            while ((entry = iddict_next(keys, &pos)) != NULL) {
                idset_discard_key(self, entry->me_key);
            }
        }
    }
    else {
        PyObject *it = idset_iterable_getiter(other);
        if (it == NULL) {
            return -1;
        }
        PyObject *key;
        int status;
        while ((status = PyIter_NextItem(it, &key)) > 0) {
            idset_discard_key(self, key);
            Py_DECREF(key);
        }
        Py_DECREF(it);
        if (status < 0) {
            return -1;
        }
    }
    if (self->fill - self->used > self->mask / 4) {
        return idset_table_resize(self, (size_t)self->used * (self->used > 50000 ? 2 : 4));
    }
    return 0;
}

static int
idset_difference_update_internal(IdentitySetObject *self, PyObject *other)
{
    int result;
    if (idsetlike_check(other)) {
        Py_BEGIN_CRITICAL_SECTION2((PyObject *)self, idsetlike_owner(other));
        result = idset_difference_update_internal_lock_held(self, other);
        Py_END_CRITICAL_SECTION2();
    }
    else {
        Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
        result = idset_difference_update_internal_lock_held(self, other);
        Py_END_CRITICAL_SECTION();
    }
    return result;
}

static int
idset_difference_update_multi(IdentitySetObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    for (Py_ssize_t i = 0; i < nargs; ++i) {
        if (idset_difference_update_internal(self, args[i]) < 0) {
            return -1;
        }
    }
    return 0;
}

/* Except when clearing self, the other operand owns each removed key. */
static int
idset_toggle_setlike_lock_held(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        return idset_clear_internal(self);
    }
    size_t used = (size_t)self->used;
    size_t key_count = (size_t)idsetlike_size(other);
    if (key_count == 0) {
        return 0;
    }
    /* Most keys survive when the source is much larger than the result. */
    if (used < (key_count >> 2) && key_count <= SIZE_MAX / 2 - used &&
        idset_table_resize(self, (used + key_count) * 2) < 0) {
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
        IdentityDictKeysObject *keys = iddictkeys_nonempty_table(other);
        Py_ssize_t pos = 0;
        const IdentityDictEntry *entry;
        while ((entry = iddict_next(keys, &pos)) != NULL) {
            if (idset_toggle_key(self, entry->me_key) < 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int
idset_toggle_setlike(IdentitySetObject *self, PyObject *other)
{
    int result;
    Py_BEGIN_CRITICAL_SECTION2((PyObject *)self, idsetlike_owner(other));
    result = idset_toggle_setlike_lock_held(self, other);
    Py_END_CRITICAL_SECTION2();
    return result;
}

static int
idset_symmetric_difference_update_internal(IdentitySetObject *self, PyObject *other)
{
    /* Consume arbitrary iterables before mutation and deduplicate their keys. */
    PyObject *source = idsetlike_check(other) ? Py_NewRef(other) :
                       (PyObject *)idset_as_set(other, (PyObject *)self);
    if (source == NULL) {
        return -1;
    }
    int status = idset_toggle_setlike(self, source);
    Py_DECREF(source);
    return status;
}

/* Python object protocol. */

static Py_ssize_t
idset_length(PyObject *op)
{
    Py_ssize_t result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = ((IdentitySetObject *)op)->used;
    Py_END_CRITICAL_SECTION();
    return result;
}

static int
idsetiter_traverse(IdentitySetIterator *it, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(it));
    Py_VISIT(it->si_set);
    return 0;
}

static int
idsetiter_clear(IdentitySetIterator *it)
{
    Py_CLEAR(it->si_set);
    return 0;
}

static void
idsetiter_dealloc(IdentitySetIterator *it)
{
    PyTypeObject *type = Py_TYPE(it);
    PyObject_GC_UnTrack(it);
    idsetiter_clear(it);
    PyObject_GC_Del(it);
    Py_DECREF(type);
}

static PyObject *
idsetiter_iternext_lock_held(IdentitySetIterator *it)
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
    idsetiter_clear(it);
    return NULL;
}

static PyObject *
idsetiter_iternext(IdentitySetIterator *it)
{
    IdentitySetObject *owner;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    owner = (IdentitySetObject *)Py_XNewRef(it->si_set);
    Py_END_CRITICAL_SECTION();
    if (owner == NULL) {
        return NULL;
    }

    PyObject *result = NULL;
    Py_BEGIN_CRITICAL_SECTION2((PyObject *)it, (PyObject *)owner);
    if (it->si_set != NULL) {
        result = idsetiter_iternext_lock_held(it);
    }
    Py_END_CRITICAL_SECTION2();
    Py_DECREF(owner);
    return result;
}

static PyObject *
idsetiter_length_hint(IdentitySetIterator *it, PyObject *Py_UNUSED(ignored))
{
    IdentitySetObject *set;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    set = (IdentitySetObject *)Py_XNewRef(it->si_set);
    Py_END_CRITICAL_SECTION();
    Py_ssize_t remaining = 0;
    if (set != NULL) {
        Py_BEGIN_CRITICAL_SECTION2((PyObject *)it, (PyObject *)set);
        if (it->si_set != NULL && it->si_used == set->used) {
            remaining = it->len;
        }
        Py_END_CRITICAL_SECTION2();
        Py_DECREF(set);
    }
    return PyLong_FromSsize_t(remaining);
}


static PyObject *
idsetiter_reduce(IdentitySetIterator *it, PyObject *Py_UNUSED(ignored))
{
    IdentitySetIterator *copy =
        PyObject_GC_New(IdentitySetIterator, Py_TYPE(it));
    if (copy == NULL) {
        return NULL;
    }
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    copy->si_set = (IdentitySetObject *)Py_XNewRef(it->si_set);
    copy->si_pos = it->si_pos;
    copy->len = it->len;
    copy->si_used = it->si_used;
    Py_END_CRITICAL_SECTION();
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
    {"__length_hint__", (PyCFunction)idsetiter_length_hint, METH_NOARGS, NULL},
    {"__reduce__", (PyCFunction)idsetiter_reduce, METH_NOARGS, NULL},
    {NULL},
};

static PyType_Slot IdentitySetIteratorType_slots[] = {
    {Py_tp_dealloc, (void *)(destructor)idsetiter_dealloc},
    {Py_tp_traverse, (void *)(traverseproc)idsetiter_traverse},
    {Py_tp_clear, (void *)(inquiry)idsetiter_clear},
    {Py_tp_iter, (void *)PyObject_SelfIter},
    {Py_tp_iternext, (void *)(iternextfunc)idsetiter_iternext},
    {Py_tp_methods, (void *)idset_iter_methods},
    {0, NULL},
};

static PyType_Spec IdentitySetIteratorType_spec = {
    .name = "collex.idset_iterator",
    .basicsize = sizeof(IdentitySetIterator),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
             Py_TPFLAGS_DISALLOW_INSTANTIATION | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = IdentitySetIteratorType_slots,
};

static PyObject *
idset_iter(IdentitySetObject *self)
{
    IdentitySetIterator *it = PyObject_GC_New(IdentitySetIterator, identity_get_state((PyObject *)self)->set_iter_type);
    if (it == NULL) {
        return NULL;
    }
    it->si_set = (IdentitySetObject *)Py_NewRef(self);
    it->si_pos = 0;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    it->len = self->used;
    it->si_used = self->used;
    Py_END_CRITICAL_SECTION();
    PyObject_GC_Track(it);
    return (PyObject *)it;
}

static PyObject *
idset_repr(IdentitySetObject *self)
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
    else if (idset_length(op) == 0) {
        result = PyUnicode_FromFormat("%U()", name);
    }
    else {
        PyObject *iter = idset_iter(self);
        PyObject *items = iter == NULL ? NULL : PySequence_List(iter);
        Py_XDECREF(iter);
        if (items == NULL) {
            goto done;
        }

        result = PyUnicode_FromFormat("%U(%R)", name, items);
        Py_DECREF(items);
    }

done:
    Py_XDECREF(name);
    if (!entered) {
        Py_ReprLeave(op);
    }
    return result;
}

static PyObject *
idset_reduce(PyObject *self, PyObject *Py_UNUSED(ignored))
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
    if ((members != NULL && idset_update_internal((IdentitySetObject *)self, members) < 0) ||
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

/* Python methods and numeric slots. */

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
    idset_clear_internal(self);
    return iterable == NULL ? 0 : idset_update_internal(self, iterable);
}

static PyObject *
idset_add(IdentitySetObject *self, PyObject *key)
{
    int status;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    status = idset_add_key(self, key);
    Py_END_CRITICAL_SECTION();
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
idset_discard(IdentitySetObject *self, PyObject *key)
{
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    idset_discard_key(self, key);
    Py_END_CRITICAL_SECTION();
    Py_RETURN_NONE;
}

static PyObject *
idset_remove(IdentitySetObject *self, PyObject *key)
{
    int status;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    status = idset_remove_key(self, key);
    Py_END_CRITICAL_SECTION();
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
idset_clear(IdentitySetObject *self, PyObject *Py_UNUSED(ignored))
{
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    idset_clear_internal(self);
    Py_END_CRITICAL_SECTION();
    Py_RETURN_NONE;
}

static PyObject *
idset_pop(IdentitySetObject *self, PyObject *Py_UNUSED(ignored))
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    result = idset_pop_impl(self);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
idset_copy(IdentitySetObject *self, PyObject *Py_UNUSED(ignored))
{
    return (PyObject *)idset_copy_internal(self);
}

static PyObject *
idset_update(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    if (idset_update_multi((IdentitySetObject *)self, args, nargs) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
idset_issubset(IdentitySetObject *self, PyObject *other)
{
    if (idsetlike_check(other)) {
        return idsetlike_richcompare((PyObject *)self, other, Py_LE);
    }
    IdentitySetObject *matches = (IdentitySetObject *)idsetlike_intersection((PyObject *)self, other);
    if (matches == NULL) {
        return NULL;
    }
    int result = matches->used == idset_length((PyObject *)self);
    Py_DECREF(matches);
    return PyBool_FromLong(result);
}

static PyObject *
idset_issuperset(IdentitySetObject *self, PyObject *other)
{
    if (idsetlike_check(other)) {
        return idsetlike_richcompare((PyObject *)self, other, Py_GE);
    }
    return idsetlike_test_membership((PyObject *)self, idset_iterable_getiter(other), 1);
}

static PyObject *
idset_symmetric_difference(IdentitySetObject *self, PyObject *other)
{
    return idsetlike_symmetric_difference((PyObject *)self, other);
}

static PyObject *
idset_symmetric_difference_update(IdentitySetObject *self, PyObject *other)
{
    if (idset_symmetric_difference_update_internal(self, other) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
idset_union(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    IdentitySetObject *result = idset_copy_internal((IdentitySetObject *)self);
    if (result != NULL && idset_update_multi(result, args, nargs) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static PyObject *
idset_intersection(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    return (PyObject *)idset_intersection_multi((IdentitySetObject *)self, args, nargs);
}

static PyObject *
idset_intersection_update(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    IdentitySetObject *set = (IdentitySetObject *)self;
    int status;
    if (nargs == 1 && (idsetlike_check(args[0]) || PyAnySet_Check(args[0]))) {
        status = idset_intersection_update_sets(set, args[0]);
    }
    else {
        status = idset_finish_update(set, idset_intersection_multi(set, args, nargs));
    }
    if (status < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
idset_difference(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    if (nargs == 1 && idsetlike_check(args[0])) {
        return idsetlike_difference(self, args[0]);
    }
    IdentitySetObject *result = idset_copy_internal((IdentitySetObject *)self);
    if (result != NULL && idset_difference_update_multi(result, args, nargs) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static PyObject *
idset_difference_update(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    if (idset_difference_update_multi((IdentitySetObject *)self, args, nargs) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static int
idset_accepts_right_operand(PyObject *other)
{
    return idset_check(other) || iddictkeys_check(other) || PyAnySet_Check(other);
}

/* Reflected calls must leave the left operand's set semantics intact. */
static int
idset_accepts_operands(PyObject *left, PyObject *right)
{
    return idset_check(left) && idset_accepts_right_operand(right);
}

static PyObject *
idset_or(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idsetlike_union(left, right);
}

static PyObject *
idset_ior(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idset_update_internal((IdentitySetObject *)left, right) < 0 ? NULL : Py_NewRef(left);
}

static PyObject *
idset_and(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idsetlike_intersection(left, right);
}

static PyObject *
idset_iand(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idset_intersection_update_sets((IdentitySetObject *)left, right) < 0 ?
        NULL : Py_NewRef(left);
}

static PyObject *
idset_sub(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idsetlike_difference(left, right);
}

static PyObject *
idset_isub(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idset_difference_update_internal((IdentitySetObject *)left, right) < 0 ?
        NULL : Py_NewRef(left);
}

static PyObject *
idset_xor(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idsetlike_symmetric_difference(left, right);
}

static PyObject *
idset_ixor(PyObject *left, PyObject *right)
{
    if (!idset_accepts_operands(left, right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return idset_symmetric_difference_update_internal((IdentitySetObject *)left, right) < 0 ?
        NULL : Py_NewRef(left);
}

static PyMethodDef idset_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__reduce__", idset_reduce, METH_NOARGS, NULL},
    {"__setstate__", idset_setstate, METH_O, NULL},
    {"__sizeof__", idset_sizeof, METH_NOARGS, "Size of the object and its table."},
    {"add", (PyCFunction)idset_add, METH_O, "Add an object by identity."},
    {"clear", (PyCFunction)idset_clear, METH_NOARGS, "Remove all objects."},
    {"copy", (PyCFunction)idset_copy, METH_NOARGS, "Return a shallow copy."},
    {"difference", (PyCFunction)(void(*)(void))idset_difference, METH_FASTCALL, "Return the set difference."},
    {"difference_update", (PyCFunction)(void(*)(void))idset_difference_update, METH_FASTCALL,
     "Remove objects present in any of the given iterables."},
    {"discard", (PyCFunction)idset_discard, METH_O, "Remove an object if present."},
    {"intersection", (PyCFunction)(void(*)(void))idset_intersection, METH_FASTCALL, "Return the intersection."},
    {"intersection_update", (PyCFunction)(void(*)(void))idset_intersection_update, METH_FASTCALL,
     "Keep objects present in all of the given iterables."},
    {"isdisjoint", (PyCFunction)idsetlike_isdisjoint, METH_O, "Test whether the sets have no common objects."},
    {"issubset", (PyCFunction)idset_issubset, METH_O, "Test whether all objects are present in another iterable."},
    {"issuperset", (PyCFunction)idset_issuperset, METH_O, "Test whether all objects from another iterable are present."},
    {"pop", (PyCFunction)idset_pop, METH_NOARGS, "Remove and return an arbitrary object."},
    {"remove", (PyCFunction)idset_remove, METH_O, "Remove an object, raising KeyError if absent."},
    {"symmetric_difference", (PyCFunction)idset_symmetric_difference, METH_O,
     "Return objects present on exactly one side."},
    {"symmetric_difference_update", (PyCFunction)idset_symmetric_difference_update, METH_O,
     "Keep objects present on exactly one side."},
    {"union", (PyCFunction)(void(*)(void))idset_union, METH_FASTCALL, "Return the union."},
    {"update", (PyCFunction)(void(*)(void))idset_update, METH_FASTCALL, "Add all objects from the given iterables."},
    {NULL},
};

static PyMemberDef idset_members[] = {
    {"__weaklistoffset__", Py_T_PYSSIZET, offsetof(IdentitySetObject, weakreflist), Py_READONLY},
    {NULL},
};

static PyType_Slot IdentitySetType_slots[] = {
    {Py_tp_dealloc, (void *)(destructor)idset_dealloc},
    {Py_tp_repr, (void *)(reprfunc)idset_repr},
    {Py_nb_subtract, (void *)idset_sub},
    {Py_nb_and, (void *)idset_and},
    {Py_nb_xor, (void *)idset_xor},
    {Py_nb_or, (void *)idset_or},
    {Py_nb_inplace_subtract, (void *)idset_isub},
    {Py_nb_inplace_and, (void *)idset_iand},
    {Py_nb_inplace_xor, (void *)idset_ixor},
    {Py_nb_inplace_or, (void *)idset_ior},
    {Py_sq_length, (void *)idset_length},
    {Py_sq_contains, (void *)idset_contains},
    {Py_tp_hash, (void *)PyObject_HashNotImplemented},
    {Py_tp_doc, (void *)"Mutable set whose objects are compared by identity."},
    {Py_tp_traverse, (void *)(traverseproc)idset_traverse},
    {Py_tp_clear, (void *)(inquiry)idset_clear_internal},
    {Py_tp_richcompare, (void *)idsetlike_richcompare},
    {Py_tp_iter, (void *)(getiterfunc)idset_iter},
    {Py_tp_methods, (void *)idset_methods},
    {Py_tp_init, (void *)idset_init},
    {Py_tp_new, (void *)idset_new},
    {Py_tp_members, (void *)idset_members},
    {Py_tp_token, (void *)&idset_token},
    {0, NULL},
};

static PyType_Spec IdentitySetType_spec = {
    .name = "collex.IdentitySet",
    .basicsize = sizeof(IdentitySetObject),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
             Py_TPFLAGS_BASETYPE | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = IdentitySetType_slots,
};

int
idset_ready(PyObject *module)
{
    identity_state *state = PyModule_GetState(module);
    state->set_iter_type = (PyTypeObject *)PyType_FromModuleAndSpec(
        module, &IdentitySetIteratorType_spec, NULL);
    state->set_type = (PyTypeObject *)PyType_FromModuleAndSpec(
        module, &IdentitySetType_spec, NULL);
    if (state->set_iter_type == NULL || state->set_type == NULL) {
        return -1;
    }
    return PyModule_AddType(module, state->set_type);
}
