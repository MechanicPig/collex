/* Identity-based set storage adapted from CPython 3.15.2's Objects/setobject.c.
   See LICENSE.cpython for the upstream license. */
#include <Python.h>
#include <stddef.h>
#include <string.h>

#define LINEAR_PROBES 9
#define PERTURB_SHIFT 5

/* Layouts from CPython 3.15.2's setobject.h. */
#define IDENTITY_SET_MINSIZE 8

typedef struct {
    PyObject *key;
    Py_hash_t hash;
} IdentitySetEntry;

typedef struct {
    PyObject_HEAD
    Py_ssize_t fill;
    Py_ssize_t used;
    Py_ssize_t mask;
    IdentitySetEntry *table;
    Py_hash_t hash;
    Py_ssize_t finger;
    IdentitySetEntry smalltable[IDENTITY_SET_MINSIZE];
    PyObject *weakreflist;
} IdentitySetObject;

typedef struct {
    PyObject_HEAD
    IdentitySetObject *set;
    Py_ssize_t position;
    Py_ssize_t remaining;
    Py_ssize_t used;
} IdentitySetIterator;

static PyObject deleted_key;

static int
slot_is_active(const IdentitySetEntry *slot)
{
    return slot->key != NULL && slot->hash != -1;
}

static IdentitySetEntry *
find_slot(IdentitySetEntry *table, size_t mask, PyObject *key, Py_hash_t hash, int insertion)
{
    size_t perturb = (size_t)hash;
    size_t i = perturb & mask;
    IdentitySetEntry *dummy = NULL;

    for (;;) {
        size_t probes = i + LINEAR_PROBES <= mask ? LINEAR_PROBES : 0;
        IdentitySetEntry *slot = &table[i];
        do {
            if (slot->key == NULL) {
                return dummy == NULL ? slot : dummy;
            }
            if (slot->key == key) {
                return slot;
            }
            if (insertion && slot->hash == -1 && dummy == NULL) {
                dummy = slot;
            }
            ++slot;
        } while (probes-- != 0);
        perturb >>= PERTURB_SHIFT;
        i = (i * 5 + 1 + perturb) & mask;
    }
}

static void
reset_table(IdentitySetObject *base)
{
    memset(base->smalltable, 0, sizeof(base->smalltable));
    base->table = base->smalltable;
    base->mask = IDENTITY_SET_MINSIZE - 1;
    base->used = base->fill = 0;
    base->hash = -1;
}

static int
rebuild_table(IdentitySetObject *base, size_t minimum)
{
    size_t capacity = IDENTITY_SET_MINSIZE;
    while (minimum >= capacity) {
        if (capacity > (size_t)PY_SSIZE_T_MAX / sizeof(IdentitySetEntry) / 2) {
            PyErr_NoMemory();
            return -1;
        }
        capacity *= 2;
    }

    IdentitySetEntry small[IDENTITY_SET_MINSIZE] = {{0}};
    IdentitySetEntry *fresh = small;
    if (capacity > IDENTITY_SET_MINSIZE) {
        fresh = PyMem_Calloc(capacity, sizeof(*fresh));
        if (fresh == NULL) {
            PyErr_NoMemory();
            return -1;
        }
    }

    IdentitySetEntry *old = base->table;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        if (slot_is_active(&old[i])) {
            IdentitySetEntry *slot = find_slot(fresh, capacity - 1, old[i].key, old[i].hash, 1);
            *slot = old[i];
        }
    }
    if (old != base->smalltable) {
        PyMem_Free(old);
    }
    if (fresh == small) {
        memcpy(base->smalltable, small, sizeof(small));
        fresh = base->smalltable;
    }
    base->table = fresh;
    base->mask = (Py_ssize_t)capacity - 1;
    base->fill = base->used;
    return 0;
}

static int
set_table_add_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    IdentitySetObject *base = self;
    IdentitySetEntry *slot = find_slot(base->table, (size_t)base->mask, key, hash, 1);
    if (slot->key == key) {
        return 0;
    }

    /* Keep room for an unsuccessful probe, including deleted slots. */
    if (slot->key == NULL && ((size_t)base->fill + 1) * 5 >= (size_t)base->mask * 3) {
        size_t multiplier = base->used > 50000 ? 2 : 4;
        if (rebuild_table(base, ((size_t)base->used + 1) * multiplier) < 0) {
            return -1;
        }
        slot = find_slot(base->table, (size_t)base->mask, key, hash, 1);
    }
    if (slot->key == NULL) {
        ++base->fill;
    }
    *slot = (IdentitySetEntry){Py_NewRef(key), hash};
    ++base->used;
    return 0;
}

static int
set_table_add(IdentitySetObject *self, PyObject *key)
{
    return set_table_add_hashed(self, key, Py_HashPointer(key));
}

static int
set_table_contains_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    return find_slot(self->table, (size_t)self->mask, key, hash, 0)->key == key;
}

static int
set_table_contains(PyObject *op, PyObject *key)
{
    return set_table_contains_hashed((IdentitySetObject *)op, key, Py_HashPointer(key));
}

static void
set_discard_slot(IdentitySetObject *self, IdentitySetEntry *slot)
{
    PyObject *key = slot->key;
    *slot = (IdentitySetEntry){&deleted_key, -1};
    --self->used;
    Py_DECREF(key);
}

static int
set_table_discard_hashed(IdentitySetObject *self, PyObject *key, Py_hash_t hash)
{
    IdentitySetEntry *slot = find_slot(self->table, (size_t)self->mask, key, hash, 0);
    if (slot->key != key) {
        return 0;
    }
    set_discard_slot(self, slot);
    return 1;
}

static int
set_table_discard(IdentitySetObject *self, PyObject *key)
{
    return set_table_discard_hashed(self, key, Py_HashPointer(key));
}

static int
set_table_remove(IdentitySetObject *self, PyObject *key)
{
    if (set_table_discard(self, key)) {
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
set_table_pop(IdentitySetObject *self)
{
    IdentitySetObject *base = self;
    if (base->used == 0) {
        PyErr_SetString(PyExc_KeyError, "pop from an empty set");
        return NULL;
    }
    Py_ssize_t i = base->finger & base->mask;
    while (!slot_is_active(&base->table[i])) {
        i = (i + 1) & base->mask;
    }
    PyObject *key = base->table[i].key;
    base->table[i] = (IdentitySetEntry){&deleted_key, -1};
    base->finger = i + 1;
    --base->used;
    return key;
}

/* Both tables are owned by IdentitySet operands. Probing and retaining keys
   here cannot invoke Python, so no iterator or temporary key reference is needed. */
static int
set_table_merge(IdentitySetObject *dest, IdentitySetObject *source)
{
    if (dest == source || source->used == 0) {
        return 0;
    }
    size_t fill = (size_t)dest->fill + (size_t)source->used;
    if (fill * 5 >= (size_t)dest->mask * 3) {
        size_t used = (size_t)dest->used + (size_t)source->used;
        if (rebuild_table(dest, used * 2) < 0) {
            return -1;
        }
    }
    if (dest->fill == 0 && dest->mask == source->mask && source->fill == source->used) {
        for (Py_ssize_t i = 0; i <= source->mask; ++i) {
            IdentitySetEntry entry = source->table[i];
            if (entry.key != NULL) {
                Py_INCREF(entry.key);
                dest->table[i] = entry;
            }
        }
        dest->fill = source->fill;
        dest->used = source->used;
        return 0;
    }
    for (Py_ssize_t i = 0; i <= source->mask; ++i) {
        IdentitySetEntry *entry = &source->table[i];
        if (slot_is_active(entry) && set_table_add_hashed(dest, entry->key, entry->hash) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
set_table_traverse(IdentitySetObject *self, visitproc visit, void *arg)
{
    IdentitySetObject *base = self;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        IdentitySetEntry *entry = &base->table[i];
        if (slot_is_active(entry)) {
            Py_VISIT(entry->key);
        }
    }
    return 0;
}

static int
set_table_clear(IdentitySetObject *self)
{
    IdentitySetObject *base = self;
    IdentitySetEntry small[IDENTITY_SET_MINSIZE];
    IdentitySetEntry *old = base->table;
    int allocated = old != base->smalltable;
    Py_ssize_t used = base->used;
    if (!allocated && used != 0) {
        memcpy(small, old, sizeof(small));
        old = small;
    }

    reset_table(base);
    for (IdentitySetEntry *entry = old; used != 0; ++entry) {
        if (slot_is_active(entry)) {
            --used;
            Py_DECREF(entry->key);
        }
    }
    if (allocated) {
        PyMem_Free(old);
    }
    return 0;
}

static void
set_table_dealloc(IdentitySetObject *self)
{
    PyObject_GC_UnTrack(self);
    if (self->weakreflist != NULL) {
        PyObject_ClearWeakRefs((PyObject *)self);
    }
    set_table_clear(self);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *
set_table_sizeof(PyObject *op, PyObject *ignored)
{
    IdentitySetObject *base = (IdentitySetObject *)op;
    size_t size = (size_t)Py_TYPE(op)->tp_basicsize;
    if (base->table != base->smalltable) {
        size += ((size_t)base->mask + 1) * sizeof(IdentitySetEntry);
    }
    return PyLong_FromSize_t(size);
}


static PyTypeObject IdentitySetType;

enum set_operation {
    SET_UNION,
    SET_INTERSECTION,
    SET_DIFFERENCE,
    SET_SYMMETRIC_DIFFERENCE,
};

static int
is_identity_set(PyObject *op)
{
    return PyObject_TypeCheck(op, &IdentitySetType);
}

static PyObject *
set_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    IdentitySetObject *self = (IdentitySetObject *)type->tp_alloc(type, 0);
    if (self != NULL) {
        reset_table(self);
    }
    return (PyObject *)self;
}

static IdentitySetObject *
set_new_empty(void)
{
    return (IdentitySetObject *)set_new(&IdentitySetType, NULL, NULL);
}

static PyObject *set_iter(IdentitySetObject *self);

static PyObject *
set_operand_iter(PyObject *source)
{
    if (is_identity_set(source)) {
        return set_iter((IdentitySetObject *)source);
    }
    if (PyAnySet_Check(source)) {
        return PySet_Type.tp_iter(source);
    }
    return PyObject_GetIter(source);
}

static int
set_update_from(IdentitySetObject *self, PyObject *source)
{
    if (source == (PyObject *)self) {
        return 0;
    }
    if (is_identity_set(source)) {
        return set_table_merge(self, (IdentitySetObject *)source);
    }
    PyObject *iterator = set_operand_iter(source);
    if (iterator == NULL) {
        return -1;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(iterator, &key)) > 0) {
        status = set_table_add(self, key);
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(iterator);
    return status;
}

static int
set_init(PyObject *op, PyObject *args, PyObject *kwargs)
{
    if (kwargs != NULL && PyDict_Size(kwargs) != 0) {
        PyErr_SetString(PyExc_TypeError, "IdentitySet takes no keyword arguments");
        return -1;
    }
    PyObject *source = NULL;
    if (!PyArg_UnpackTuple(args, "IdentitySet", 0, 1, &source)) {
        return -1;
    }
    IdentitySetObject *self = (IdentitySetObject *)op;
    set_table_clear(self);
    return source == NULL ? 0 : set_update_from(self, source);
}

static PyObject *
set_copy(IdentitySetObject *self, PyObject *ignored)
{
    IdentitySetObject *result = set_new_empty();
    if (result != NULL && set_table_merge(result, self) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static IdentitySetObject *
as_identity_set(PyObject *other)
{
    if (is_identity_set(other)) {
        return (IdentitySetObject *)Py_NewRef(other);
    }
    IdentitySetObject *result = set_new_empty();
    if (result != NULL && set_update_from(result, other) < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static int
operator_accepts(PyObject *other)
{
    return is_identity_set(other) || PyAnySet_Check(other);
}

static PyObject *
set_add(IdentitySetObject *self, PyObject *key)
{
    if (set_table_add(self, key) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
set_discard(IdentitySetObject *self, PyObject *key)
{
    set_table_discard(self, key);
    Py_RETURN_NONE;
}

static PyObject *
set_remove(IdentitySetObject *self, PyObject *key)
{
    if (set_table_remove(self, key) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
set_clear(IdentitySetObject *self, PyObject *ignored)
{
    set_table_clear(self);
    Py_RETURN_NONE;
}

static PyObject *
set_pop(IdentitySetObject *self, PyObject *ignored)
{
    return set_table_pop(self);
}

static PyObject *
set_update(IdentitySetObject *self, PyObject *args)
{
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    for (Py_ssize_t i = 0; i < n; ++i) {
        if (set_update_from(self, PyTuple_GET_ITEM(args, i)) < 0) {
            return NULL;
        }
    }
    Py_RETURN_NONE;
}

static int
add_matching(IdentitySetObject *result, IdentitySetObject *source,
             IdentitySetObject *other, int include_matches)
{
    IdentitySetObject *base = source;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        IdentitySetEntry *entry = &base->table[i];
        PyObject *key = entry->key;
        if (slot_is_active(entry) &&
            set_table_contains_hashed(other, key, entry->hash) == include_matches &&
            set_table_add_hashed(result, key, entry->hash) < 0) {
            return -1;
        }
    }
    return 0;
}

static IdentitySetObject *
set_combine(IdentitySetObject *left, IdentitySetObject *right,
            enum set_operation operation)
{
    if (operation == SET_UNION) {
        IdentitySetObject *result = (IdentitySetObject *)set_copy(left, NULL);
        if (result != NULL && set_table_merge(result, right) < 0) {
            Py_CLEAR(result);
        }
        return result;
    }

    IdentitySetObject *result = set_new_empty();
    if (result == NULL) {
        return NULL;
    }
    if (add_matching(result, left, right, operation == SET_INTERSECTION) < 0 ||
        (operation == SET_SYMMETRIC_DIFFERENCE && add_matching(result, right, left, 0) < 0)) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
set_intersection_one(IdentitySetObject *left, PyObject *other)
{
    if (is_identity_set(other)) {
        IdentitySetObject *right = (IdentitySetObject *)other;
        if (left == right) {
            return (IdentitySetObject *)set_copy(left, NULL);
        }
        if (left->used < right->used) {
            return set_combine(right, left, SET_INTERSECTION);
        }
        return set_combine(left, right, SET_INTERSECTION);
    }

    PyObject *iterator = set_operand_iter(other);
    if (iterator == NULL) {
        return NULL;
    }
    IdentitySetObject *result = set_new_empty();
    if (result == NULL) {
        Py_DECREF(iterator);
        return NULL;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(iterator, &key)) > 0) {
        int found = set_table_contains((PyObject *)left, key);
        if (found) {
            status = set_table_add(result, key);
        }
        Py_DECREF(key);
        if (status < 0 || (found && result->used >= left->used)) {
            break;
        }
    }
    Py_DECREF(iterator);
    if (status < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static IdentitySetObject *
intersect_all(IdentitySetObject *self, PyObject *args)
{
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    if (n == 0) {
        return (IdentitySetObject *)set_copy(self, NULL);
    }
    IdentitySetObject *result = (IdentitySetObject *)Py_NewRef(self);
    for (Py_ssize_t i = 0; i < n; ++i) {
        IdentitySetObject *next = set_intersection_one(result, PyTuple_GET_ITEM(args, i));
        Py_DECREF(result);
        result = next;
        if (result == NULL) {
            return NULL;
        }
    }
    return result;
}

static int
discard_from_iterable(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        return set_table_clear(self);
    }
    if (is_identity_set(other)) {
        IdentitySetObject *right = (IdentitySetObject *)other;
        /* A removed key remains owned by right. Its decref cannot reenter
           Python while either table is being scanned. */
        if ((right->used >> 3) > self->used) {
            for (Py_ssize_t i = 0; i <= self->mask; ++i) {
                IdentitySetEntry *entry = &self->table[i];
                if (slot_is_active(entry) &&
                    set_table_contains_hashed(right, entry->key, entry->hash)) {
                    set_discard_slot(self, entry);
                }
            }
        }
        else {
            for (Py_ssize_t i = 0; i <= right->mask; ++i) {
                IdentitySetEntry *entry = &right->table[i];
                if (slot_is_active(entry)) {
                    set_table_discard_hashed(self, entry->key, entry->hash);
                }
            }
        }
    }
    else {
        PyObject *iterator = set_operand_iter(other);
        if (iterator == NULL) {
            return -1;
        }
        PyObject *key;
        int status;
        while ((status = PyIter_NextItem(iterator, &key)) > 0) {
            set_table_discard(self, key);
            Py_DECREF(key);
        }
        Py_DECREF(iterator);
        if (status < 0) {
            return -1;
        }
    }
    if (self->fill - self->used > self->mask / 4) {
        size_t multiplier = self->used > 50000 ? 2 : 4;
        return rebuild_table(self, (size_t)self->used * multiplier);
    }
    return 0;
}

static int
discard_all(IdentitySetObject *self, PyObject *args)
{
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    for (Py_ssize_t i = 0; i < n; ++i) {
        if (discard_from_iterable(self, PyTuple_GET_ITEM(args, i)) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
is_subset(IdentitySetObject *left, IdentitySetObject *right)
{
    if (left->used > right->used) {
        return 0;
    }
    IdentitySetObject *base = left;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        IdentitySetEntry *entry = &base->table[i];
        PyObject *key = entry->key;
        if (slot_is_active(entry) && !set_table_contains_hashed(right, key, entry->hash)) {
            return 0;
        }
    }
    return 1;
}

/* Publish the replacement before releasing elements that may run finalizers. */
static void
replace_contents(IdentitySetObject *self, IdentitySetObject *replacement)
{
    IdentitySetObject *left = self;
    IdentitySetObject *right = replacement;
    IdentitySetEntry *left_table = left->table;
    IdentitySetEntry *right_table = right->table;
    int left_inline = left_table == left->smalltable;
    int right_inline = right_table == right->smalltable;
    IdentitySetEntry small[IDENTITY_SET_MINSIZE];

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
finish_update(IdentitySetObject *self, IdentitySetObject *result)
{
    if (result == NULL) {
        return NULL;
    }
    replace_contents(self, result);
    Py_DECREF(result);
    Py_RETURN_NONE;
}

static PyObject *
set_symmetric_difference(IdentitySetObject *self, PyObject *other)
{
    IdentitySetObject *right = as_identity_set(other);
    if (right == NULL) {
        return NULL;
    }
    IdentitySetObject *result = set_combine(self, right, SET_SYMMETRIC_DIFFERENCE);
    Py_DECREF(right);
    return (PyObject *)result;
}

static PyObject *
set_symmetric_difference_update(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        set_table_clear(self);
        Py_RETURN_NONE;
    }
    IdentitySetObject *right = as_identity_set(other);
    if (right == NULL) {
        return NULL;
    }
    for (Py_ssize_t i = 0; i <= right->mask; ++i) {
        IdentitySetEntry *entry = &right->table[i];
        if (!slot_is_active(entry)) {
            continue;
        }
        /* right owns the key even when removing it from self. */
        if (!set_table_discard_hashed(self, entry->key, entry->hash) &&
            set_table_add_hashed(self, entry->key, entry->hash) < 0) {
            Py_DECREF(right);
            return NULL;
        }
    }
    Py_DECREF(right);
    Py_RETURN_NONE;
}

static PyObject *
set_issubset(IdentitySetObject *self, PyObject *other)
{
    if (is_identity_set(other)) {
        return PyBool_FromLong(is_subset(self, (IdentitySetObject *)other));
    }
    IdentitySetObject *matches = set_intersection_one(self, other);
    if (matches == NULL) {
        return NULL;
    }
    int result = matches->used == self->used;
    Py_DECREF(matches);
    return PyBool_FromLong(result);
}

static PyObject *
test_membership(IdentitySetObject *self, PyObject *other, int expected, int native)
{
    PyObject *iterator = native ? set_operand_iter(other) : PyObject_GetIter(other);
    if (iterator == NULL) {
        return NULL;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(iterator, &key)) > 0) {
        int found = set_table_contains((PyObject *)self, key);
        Py_DECREF(key);
        if (found != expected) {
            Py_DECREF(iterator);
            Py_RETURN_FALSE;
        }
    }
    Py_DECREF(iterator);
    return status < 0 ? NULL : Py_NewRef(Py_True);
}

static PyObject *
set_issuperset(IdentitySetObject *self, PyObject *other)
{
    if (is_identity_set(other)) {
        return PyBool_FromLong(is_subset((IdentitySetObject *)other, self));
    }
    return test_membership(self, other, 1, 1);
}

static PyObject *
set_isdisjoint(IdentitySetObject *self, PyObject *other)
{
    if ((PyObject *)self == other) {
        return PyBool_FromLong(self->used == 0);
    }
    if (Py_IS_TYPE(other, &IdentitySetType)) {
        IdentitySetObject *left = self;
        IdentitySetObject *right = (IdentitySetObject *)other;
        if (left->used > right->used) {
            IdentitySetObject *swap = left;
            left = right;
            right = swap;
        }
        for (Py_ssize_t i = 0; i <= left->mask; ++i) {
            IdentitySetEntry *entry = &left->table[i];
            if (slot_is_active(entry) &&
                set_table_contains_hashed(right, entry->key, entry->hash)) {
                Py_RETURN_FALSE;
            }
        }
        Py_RETURN_TRUE;
    }
    return test_membership(self, other, 0, PyAnySet_CheckExact(other));
}

static PyObject *
set_binary(PyObject *left, PyObject *right, enum set_operation operation, int inplace)
{
    /* Decline reflected calls that would change the left operand's set semantics. */
    if (!is_identity_set(left) || !operator_accepts(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }

    IdentitySetObject *self = (IdentitySetObject *)left;
    if (inplace) {
        PyObject *result;
        switch (operation) {
            case SET_UNION:
                return set_update_from(self, right) < 0 ? NULL : Py_NewRef(left);
            case SET_DIFFERENCE:
                return discard_from_iterable(self, right) < 0 ? NULL : Py_NewRef(left);
            case SET_SYMMETRIC_DIFFERENCE:
                result = set_symmetric_difference_update(self, right);
                break;
            case SET_INTERSECTION:
                result = finish_update(self, set_intersection_one(self, right));
                break;
        }
        if (result == NULL) {
            return NULL;
        }
        Py_DECREF(result);
        return Py_NewRef(left);
    }
    IdentitySetObject *b = as_identity_set(right);
    IdentitySetObject *result = b == NULL ? NULL : set_combine(self, b, operation);
    Py_XDECREF(b);
    return (PyObject *)result;
}

static PyObject *
set_compare(PyObject *left, PyObject *right, int op)
{
    if (!is_identity_set(right)) {
        if (op == Py_EQ || op == Py_NE) {
            Py_RETURN_NOTIMPLEMENTED;
        }
        if (!operator_accepts(right)) {
            Py_RETURN_NOTIMPLEMENTED;
        }
    }
    IdentitySetObject *a = (IdentitySetObject *)left;
    IdentitySetObject *b = as_identity_set(right);
    if (b == NULL) {
        return NULL;
    }
    int result;
    switch (op) {
        case Py_EQ:
            result = a == b || (a->used == b->used && is_subset(a, b));
            break;
        case Py_NE:
            result = a != b && (a->used != b->used || !is_subset(a, b));
            break;
        case Py_LT:
            result = a->used < b->used && is_subset(a, b);
            break;
        case Py_LE:
            result = a == b || is_subset(a, b);
            break;
        case Py_GT:
            result = a->used > b->used && is_subset(b, a);
            break;
        case Py_GE:
            result = a == b || is_subset(b, a);
            break;
        default:
            Py_DECREF(b);
            Py_RETURN_NOTIMPLEMENTED;
    }
    Py_DECREF(b);
    return PyBool_FromLong(result);
}

static Py_ssize_t
set_length(PyObject *op)
{
    return ((IdentitySetObject *)op)->used;
}

static int
setiter_traverse(IdentitySetIterator *self, visitproc visit, void *arg)
{
    Py_VISIT(self->set);
    return 0;
}

static int
setiter_clear(IdentitySetIterator *self)
{
    Py_CLEAR(self->set);
    return 0;
}

static void
setiter_dealloc(IdentitySetIterator *self)
{
    PyObject_GC_UnTrack(self);
    setiter_clear(self);
    PyObject_GC_Del(self);
}

static PyObject *
setiter_next(IdentitySetIterator *self)
{
    IdentitySetObject *set = self->set;
    if (set == NULL) {
        return NULL;
    }
    if (set->used != self->used) {
        self->used = -1;
        PyErr_SetString(PyExc_RuntimeError, "Set changed size during iteration");
        return NULL;
    }
    IdentitySetObject *base = set;
    while (self->position <= base->mask) {
        IdentitySetEntry *entry = &base->table[self->position++];
        if (slot_is_active(entry)) {
            --self->remaining;
            return Py_NewRef(entry->key);
        }
    }
    setiter_clear(self);
    return NULL;
}

static PyObject *
setiter_length_hint(IdentitySetIterator *self, PyObject *ignored)
{
    Py_ssize_t remaining = self->set != NULL && self->used == self->set->used ?
        self->remaining : 0;
    return PyLong_FromSsize_t(remaining);
}

static PyTypeObject IdentitySetIteratorType;

static PyObject *
setiter_reduce(IdentitySetIterator *self, PyObject *ignored)
{
    IdentitySetIterator *copy =
        PyObject_GC_New(IdentitySetIterator, &IdentitySetIteratorType);
    if (copy == NULL) {
        return NULL;
    }
    copy->set = (IdentitySetObject *)Py_XNewRef(self->set);
    copy->position = self->position;
    copy->remaining = self->remaining;
    copy->used = self->used;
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

static PyMethodDef setiter_methods[] = {
    {"__length_hint__", (PyCFunction)setiter_length_hint, METH_NOARGS, NULL},
    {"__reduce__", (PyCFunction)setiter_reduce, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject IdentitySetIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.idset_iterator",
    .tp_basicsize = sizeof(IdentitySetIterator),
    .tp_dealloc = (destructor)setiter_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)setiter_traverse,
    .tp_clear = (inquiry)setiter_clear,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = (iternextfunc)setiter_next,
    .tp_methods = setiter_methods,
};

static PyObject *
set_iter(IdentitySetObject *self)
{
    IdentitySetIterator *iterator = PyObject_GC_New(IdentitySetIterator, &IdentitySetIteratorType);
    if (iterator == NULL) {
        return NULL;
    }
    iterator->set = (IdentitySetObject *)Py_NewRef(self);
    iterator->position = 0;
    iterator->remaining = self->used;
    iterator->used = self->used;
    PyObject_GC_Track(iterator);
    return (PyObject *)iterator;
}

static PyObject *
set_repr_items(IdentitySetObject *self)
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
    for (Py_ssize_t i = 0; i <= self->mask; ++i) {
        IdentitySetEntry *entry = &self->table[i];
        if (slot_is_active(entry)) {
            PyList_SET_ITEM(items, index++, Py_NewRef(entry->key));
        }
    }
    return items;
}

static PyObject *
set_repr(IdentitySetObject *self)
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
            PyObject *items = set_repr_items(self);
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
set_reduce(PyObject *self, PyObject *ignored)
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
set_setstate(PyObject *self, PyObject *state)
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
    if ((members != NULL && set_update_from((IdentitySetObject *)self, members) < 0) ||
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
set_union(IdentitySetObject *self, PyObject *args)
{
    IdentitySetObject *result = (IdentitySetObject *)set_copy(self, NULL);
    if (result != NULL) {
        PyObject *updated = set_update(result, args);
        if (updated == NULL) {
            Py_CLEAR(result);
        }
        Py_XDECREF(updated);
    }
    return (PyObject *)result;
}

static PyObject *
set_intersection(IdentitySetObject *self, PyObject *args)
{
    return (PyObject *)intersect_all(self, args);
}

static PyObject *
set_intersection_update(IdentitySetObject *self, PyObject *args)
{
    return finish_update(self, intersect_all(self, args));
}

static PyObject *
set_difference(IdentitySetObject *self, PyObject *args)
{
    IdentitySetObject *result = (IdentitySetObject *)set_copy(self, NULL);
    if (result != NULL && discard_all(result, args) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static PyObject *
set_difference_update(IdentitySetObject *self, PyObject *args)
{
    if (discard_all(self, args) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}
static PyObject *
set_union_operator(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_UNION, 0);
}

static PyObject *
set_reflected_operator(PyObject *self, PyObject *other)
{
    Py_RETURN_NOTIMPLEMENTED;
}

static PyObject *
set_union_operator_inplace(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_UNION, 1);
}

static PyObject *
set_intersection_operator(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_INTERSECTION, 0);
}

static PyObject *
set_intersection_operator_inplace(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_INTERSECTION, 1);
}

static PyObject *
set_difference_operator(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_DIFFERENCE, 0);
}

static PyObject *
set_difference_operator_inplace(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_DIFFERENCE, 1);
}

static PyObject *
set_symmetric_difference_operator(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_SYMMETRIC_DIFFERENCE, 0);
}

static PyObject *
set_symmetric_difference_operator_inplace(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_SYMMETRIC_DIFFERENCE, 1);
}

static PyMethodDef set_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__rand__", set_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__reduce__", set_reduce, METH_NOARGS, NULL},
    {"__ror__", set_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__rsub__", set_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__rxor__", set_reflected_operator, METH_O | METH_COEXIST, NULL},
    {"__setstate__", set_setstate, METH_O, NULL},
    {"__sizeof__", set_table_sizeof, METH_NOARGS, "Size of the object and its table."},
    {"add", (PyCFunction)set_add, METH_O, "Add an object by identity."},
    {"clear", (PyCFunction)set_clear, METH_NOARGS, "Remove all objects."},
    {"copy", (PyCFunction)set_copy, METH_NOARGS, "Return a shallow copy."},
    {"difference", (PyCFunction)set_difference, METH_VARARGS, "Return the set difference."},
    {"difference_update", (PyCFunction)set_difference_update, METH_VARARGS,
     "Remove objects present in any of the given iterables."},
    {"discard", (PyCFunction)set_discard, METH_O, "Remove an object if present."},
    {"intersection", (PyCFunction)set_intersection, METH_VARARGS, "Return the intersection."},
    {"intersection_update", (PyCFunction)set_intersection_update, METH_VARARGS,
     "Keep objects present in all of the given iterables."},
    {"isdisjoint", (PyCFunction)set_isdisjoint, METH_O, "Test whether the sets have no common objects."},
    {"issubset", (PyCFunction)set_issubset, METH_O, "Test whether all objects are present in another iterable."},
    {"issuperset", (PyCFunction)set_issuperset, METH_O, "Test whether all objects from another iterable are present."},
    {"pop", (PyCFunction)set_pop, METH_NOARGS, "Remove and return an arbitrary object."},
    {"remove", (PyCFunction)set_remove, METH_O, "Remove an object, raising KeyError if absent."},
    {"symmetric_difference", (PyCFunction)set_symmetric_difference, METH_O,
     "Return objects present on exactly one side."},
    {"symmetric_difference_update", (PyCFunction)set_symmetric_difference_update, METH_O,
     "Keep objects present on exactly one side."},
    {"union", (PyCFunction)set_union, METH_VARARGS, "Return the union."},
    {"update", (PyCFunction)set_update, METH_VARARGS, "Add all objects from the given iterables."},
    {NULL},
};

static PySequenceMethods set_sequence = {
    .sq_length = set_length,
    .sq_contains = set_table_contains,
};

static PyNumberMethods set_number = {
    .nb_subtract = set_difference_operator,
    .nb_and = set_intersection_operator,
    .nb_xor = set_symmetric_difference_operator,
    .nb_or = set_union_operator,
    .nb_inplace_subtract = set_difference_operator_inplace,
    .nb_inplace_and = set_intersection_operator_inplace,
    .nb_inplace_xor = set_symmetric_difference_operator_inplace,
    .nb_inplace_or = set_union_operator_inplace,
};

static PyTypeObject IdentitySetType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.IdentitySet",
    .tp_basicsize = sizeof(IdentitySetObject),
    .tp_dealloc = (destructor)set_table_dealloc,
    .tp_repr = (reprfunc)set_repr,
    .tp_as_number = &set_number,
    .tp_as_sequence = &set_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_BASETYPE,
    .tp_doc = "Mutable set whose objects are compared by identity.",
    .tp_traverse = (traverseproc)set_table_traverse,
    .tp_clear = (inquiry)set_table_clear,
    .tp_richcompare = set_compare,
    .tp_iter = (getiterfunc)set_iter,
    .tp_methods = set_methods,
    .tp_init = set_init,
    .tp_weaklistoffset = offsetof(IdentitySetObject, weakreflist),
    .tp_new = set_new,
};

int
identity_set_check_layout(void)
{
#define SAME_OFFSET(member) \
    (offsetof(IdentitySetObject, member) == offsetof(PySetObject, member))
    if (sizeof(IdentitySetObject) != sizeof(PySetObject) ||
        PySet_Type.tp_basicsize != (Py_ssize_t)sizeof(IdentitySetObject) ||
        PySet_Type.tp_itemsize != 0 ||
        PySet_Type.tp_weaklistoffset != (Py_ssize_t)offsetof(IdentitySetObject, weakreflist) ||
        !SAME_OFFSET(ob_base) || !SAME_OFFSET(fill) || !SAME_OFFSET(used) ||
        !SAME_OFFSET(mask) || !SAME_OFFSET(table) || !SAME_OFFSET(hash) ||
        !SAME_OFFSET(finger) || !SAME_OFFSET(smalltable) || !SAME_OFFSET(weakreflist) ||
        sizeof(IdentitySetEntry) != sizeof(setentry) ||
        offsetof(IdentitySetEntry, key) != offsetof(setentry, key) ||
        offsetof(IdentitySetEntry, hash) != offsetof(setentry, hash) ||
        IDENTITY_SET_MINSIZE != PySet_MINSIZE) {
        PyErr_SetString(PyExc_ImportError, "IdentitySet layout differs from CPython set");
        return -1;
    }
#undef SAME_OFFSET
    return 0;
}

int
identity_set_ready(PyObject *module, PyObject *abc)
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
