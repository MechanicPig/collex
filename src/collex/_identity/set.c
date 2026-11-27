/* Identity-based set storage adapted from CPython 3.15.2's Objects/setobject.c.
   See LICENSE.cpython for the upstream license. */
#include <Python.h>
#include <stddef.h>
#include <string.h>

#define LINEAR_PROBES 9
#define PERTURB_SHIFT 5

typedef struct {
    PySetObject base;
    size_t version;
} IdentitySetObject;

typedef struct {
    PyObject_HEAD
    IdentitySetObject *set;
    Py_ssize_t position;
    Py_ssize_t remaining;
    size_t version;
} IdentitySetIterator;

static PyObject deleted_key;

static int
slot_is_active(const setentry *slot)
{
    return slot->key != NULL && slot->hash != -1;
}

static setentry *
find_slot(setentry *table, size_t mask, PyObject *key, Py_hash_t hash, int insertion)
{
    size_t perturb = (size_t)hash;
    size_t i = perturb & mask;
    setentry *dummy = NULL;

    for (;;) {
        size_t probes = i + LINEAR_PROBES <= mask ? LINEAR_PROBES : 0;
        setentry *slot = &table[i];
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
reset_table(PySetObject *base)
{
    memset(base->smalltable, 0, sizeof(base->smalltable));
    base->table = base->smalltable;
    base->mask = PySet_MINSIZE - 1;
    base->used = base->fill = base->finger = 0;
    base->hash = -1;
}

static int
rebuild_table(PySetObject *base, size_t minimum)
{
    size_t capacity = PySet_MINSIZE;
    while (minimum >= capacity) {
        if (capacity > (size_t)PY_SSIZE_T_MAX / sizeof(setentry) / 2) {
            PyErr_NoMemory();
            return -1;
        }
        capacity *= 2;
    }

    setentry small[PySet_MINSIZE] = {{0}};
    setentry *fresh = small;
    if (capacity > PySet_MINSIZE) {
        fresh = PyMem_Calloc(capacity, sizeof(*fresh));
        if (fresh == NULL) {
            PyErr_NoMemory();
            return -1;
        }
    }

    setentry *old = base->table;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        if (slot_is_active(&old[i])) {
            setentry *slot = find_slot(fresh, capacity - 1, old[i].key, old[i].hash, 1);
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
set_table_add(IdentitySetObject *self, PyObject *key)
{
    PySetObject *base = &self->base;
    Py_hash_t hash = Py_HashPointer(key);
    setentry *slot = find_slot(base->table, (size_t)base->mask, key, hash, 1);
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
    *slot = (setentry){Py_NewRef(key), hash};
    ++base->used;
    ++self->version;
    return 0;
}

static int
set_table_contains(PyObject *op, PyObject *key)
{
    PySetObject *base = &((IdentitySetObject *)op)->base;
    return find_slot(base->table, (size_t)base->mask, key, Py_HashPointer(key), 0)->key == key;
}

static int
set_table_discard(IdentitySetObject *self, PyObject *key)
{
    PySetObject *base = &self->base;
    setentry *slot = find_slot(base->table, (size_t)base->mask, key, Py_HashPointer(key), 0);
    if (slot->key != key) {
        return 0;
    }
    *slot = (setentry){&deleted_key, -1};
    --base->used;
    ++self->version;
    Py_DECREF(key);
    return 1;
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
    PySetObject *base = &self->base;
    if (base->used == 0) {
        PyErr_SetString(PyExc_KeyError, "pop from an empty IdentitySet");
        return NULL;
    }
    Py_ssize_t i = base->finger & base->mask;
    while (!slot_is_active(&base->table[i])) {
        i = (i + 1) & base->mask;
    }
    PyObject *key = base->table[i].key;
    base->table[i] = (setentry){&deleted_key, -1};
    base->finger = i + 1;
    --base->used;
    ++self->version;
    return key;
}

static int
set_table_copy(IdentitySetObject *dest, IdentitySetObject *source)
{
    PySetObject *base = &source->base;
    if (base->used >= PySet_MINSIZE / 2 &&
        rebuild_table(&dest->base, (size_t)base->used * 2) < 0) {
        return -1;
    }
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        setentry *entry = &base->table[i];
        if (slot_is_active(entry) && set_table_add(dest, entry->key) < 0) {
            return -1;
        }
    }
    return 0;
}

static int
set_table_traverse(IdentitySetObject *self, visitproc visit, void *arg)
{
    PySetObject *base = &self->base;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        setentry *entry = &base->table[i];
        if (slot_is_active(entry)) {
            Py_VISIT(entry->key);
        }
    }
    return 0;
}

static int
set_table_clear(IdentitySetObject *self)
{
    PySetObject *base = &self->base;
    setentry small[PySet_MINSIZE];
    setentry *old = base->table;
    int allocated = old != base->smalltable;
    Py_ssize_t used = base->used;
    if (!allocated && used != 0) {
        memcpy(small, old, sizeof(small));
        old = small;
    }

    reset_table(base);
    if (used != 0) {
        ++self->version;
    }
    for (setentry *entry = old; used != 0; ++entry) {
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
    if (self->base.weakreflist != NULL) {
        PyObject_ClearWeakRefs((PyObject *)self);
    }
    set_table_clear(self);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *
set_table_sizeof(PyObject *op, PyObject *ignored)
{
    PySetObject *base = &((IdentitySetObject *)op)->base;
    size_t size = (size_t)Py_TYPE(op)->tp_basicsize;
    if (base->table != base->smalltable) {
        size += ((size_t)base->mask + 1) * sizeof(setentry);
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
        reset_table(&self->base);
    }
    return (PyObject *)self;
}

static IdentitySetObject *
set_new_empty(void)
{
    return (IdentitySetObject *)set_new(&IdentitySetType, NULL, NULL);
}

static int
set_update_from(IdentitySetObject *self, PyObject *source)
{
    if (source == (PyObject *)self) {
        return 0;
    }
    if (is_identity_set(source) && self->base.fill == 0) {
        return set_table_copy(self, (IdentitySetObject *)source);
    }
    PyObject *iterator = PyObject_GetIter(source);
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
    if (result != NULL && set_table_copy(result, self) < 0) {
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
    if (is_identity_set(other) || PyAnySet_Check(other) ||
        PyObject_TypeCheck(other, &PyDictKeys_Type) ||
        PyObject_TypeCheck(other, &PyDictItems_Type)) {
        return 1;
    }
    PyObject *abc = PyImport_ImportModule("collections.abc");
    if (abc == NULL) {
        return -1;
    }
    PyObject *type = PyObject_GetAttrString(abc, "Set");
    Py_DECREF(abc);
    if (type == NULL) {
        return -1;
    }
    int result = PyObject_IsInstance(other, type);
    Py_DECREF(type);
    return result;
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
    PySetObject *base = &source->base;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        setentry *entry = &base->table[i];
        PyObject *key = entry->key;
        if (slot_is_active(entry) &&
            set_table_contains((PyObject *)other, key) == include_matches &&
            set_table_add(result, key) < 0) {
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
        if (result != NULL && add_matching(result, right, left, 0) < 0) {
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

/* Only matching identities need to be retained from an arbitrary iterable. */
static IdentitySetObject *
collect_matches(IdentitySetObject *left, PyObject *other)
{
    PyObject *iterator = PyObject_GetIter(other);
    if (iterator == NULL) {
        return NULL;
    }
    IdentitySetObject *matches = set_new_empty();
    if (matches == NULL) {
        Py_DECREF(iterator);
        return NULL;
    }
    size_t version = left->version;
    PyObject *key;
    int status = 0;
    while (matches->base.used < left->base.used && (status = PyIter_NextItem(iterator, &key)) > 0) {
        if (set_table_contains((PyObject *)left, key)) {
            status = set_table_add(matches, key);
        }
        Py_DECREF(key);
        if (status < 0) {
            break;
        }
        if (version != left->version) {
            PyErr_SetString(PyExc_RuntimeError, "IdentitySet changed during iteration");
            status = -1;
            break;
        }
    }
    Py_DECREF(iterator);
    if (status < 0) {
        Py_CLEAR(matches);
    }
    return matches;
}

static IdentitySetObject *
combine_iterables(IdentitySetObject *self, PyObject *args, enum set_operation operation)
{
    IdentitySetObject *result = (IdentitySetObject *)set_copy(self, NULL);
    if (result == NULL) {
        return NULL;
    }
    Py_ssize_t n = PyTuple_GET_SIZE(args);
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject *other = PyTuple_GET_ITEM(args, i);
        if (operation == SET_UNION) {
            if (set_update_from(result, other) < 0) {
                Py_CLEAR(result);
                return NULL;
            }
        }
        else {
            IdentitySetObject *right = is_identity_set(other) ?
                (IdentitySetObject *)Py_NewRef(other) : collect_matches(result, other);
            if (right == NULL) {
                Py_CLEAR(result);
                return NULL;
            }
            IdentitySetObject *next = set_combine(result, right, operation);
            Py_DECREF(right);
            Py_DECREF(result);
            result = next;
            if (result == NULL) {
                return NULL;
            }
        }
    }
    return result;
}

static int
is_subset(IdentitySetObject *left, IdentitySetObject *right)
{
    if (left->base.used > right->base.used) {
        return 0;
    }
    PySetObject *base = &left->base;
    for (Py_ssize_t i = 0; i <= base->mask; ++i) {
        setentry *entry = &base->table[i];
        PyObject *key = entry->key;
        if (slot_is_active(entry) && !set_table_contains((PyObject *)right, key)) {
            return 0;
        }
    }
    return 1;
}

/* Publish the replacement before releasing elements that may run finalizers. */
static void
replace_contents(IdentitySetObject *self, IdentitySetObject *replacement)
{
    if (self->base.used == replacement->base.used && is_subset(self, replacement)) {
        return;
    }
    PySetObject *left = &self->base;
    PySetObject *right = &replacement->base;
    setentry *left_table = left->table;
    setentry *right_table = right->table;
    int left_inline = left_table == left->smalltable;
    int right_inline = right_table == right->smalltable;
    setentry small[PySet_MINSIZE];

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

    Py_ssize_t mask = left->mask, used = left->used, fill = left->fill, finger = left->finger;
    left->mask = right->mask;
    left->used = right->used;
    left->fill = right->fill;
    left->finger = right->finger;
    right->mask = mask;
    right->used = used;
    right->fill = fill;
    right->finger = finger;
    ++self->version;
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
    return finish_update(self, (IdentitySetObject *)set_symmetric_difference(self, other));
}

static PyObject *
set_issubset(IdentitySetObject *self, PyObject *other)
{
    if (is_identity_set(other)) {
        return PyBool_FromLong(is_subset(self, (IdentitySetObject *)other));
    }
    IdentitySetObject *matches = collect_matches(self, other);
    if (matches == NULL) {
        return NULL;
    }
    int result = matches->base.used == self->base.used;
    Py_DECREF(matches);
    return PyBool_FromLong(result);
}

static PyObject *
test_membership(IdentitySetObject *self, PyObject *other, int expected)
{
    PyObject *iterator = PyObject_GetIter(other);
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
    return test_membership(self, other, 1);
}

static PyObject *
set_isdisjoint(IdentitySetObject *self, PyObject *other)
{
    return test_membership(self, other, 0);
}

static PyObject *
set_binary(PyObject *left, PyObject *right, enum set_operation operation, int inplace)
{
    int accepted = operator_accepts(is_identity_set(left) ? right : left);
    if (accepted < 0) {
        return NULL;
    }
    if (!accepted) {
        Py_RETURN_NOTIMPLEMENTED;
    }

    if (inplace && operation == SET_UNION) {
        if (set_update_from((IdentitySetObject *)left, right) < 0) {
            return NULL;
        }
        return Py_NewRef(left);
    }
    IdentitySetObject *a = as_identity_set(left);
    if (a == NULL) {
        return NULL;
    }
    IdentitySetObject *b = as_identity_set(right);
    IdentitySetObject *result = b == NULL ? NULL : set_combine(a, b, operation);
    Py_XDECREF(b);
    Py_DECREF(a);
    if (result != NULL && inplace) {
        replace_contents((IdentitySetObject *)left, result);
        Py_DECREF(result);
        return Py_NewRef(left);
    }
    return (PyObject *)result;
}

static PyObject *
set_compare(PyObject *left, PyObject *right, int op)
{
    if (!is_identity_set(right)) {
        if (op == Py_EQ || op == Py_NE) {
            Py_RETURN_NOTIMPLEMENTED;
        }
        int accepted = operator_accepts(right);
        if (accepted < 0) {
            return NULL;
        }
        if (!accepted) {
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
            result = a == b || (a->base.used == b->base.used && is_subset(a, b));
            break;
        case Py_NE:
            result = a != b && (a->base.used != b->base.used || !is_subset(a, b));
            break;
        case Py_LT:
            result = a->base.used < b->base.used && is_subset(a, b);
            break;
        case Py_LE:
            result = a == b || is_subset(a, b);
            break;
        case Py_GT:
            result = a->base.used > b->base.used && is_subset(b, a);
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
    return ((IdentitySetObject *)op)->base.used;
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
    if (set->version != self->version) {
        PyErr_SetString(PyExc_RuntimeError, "IdentitySet changed during iteration");
        return NULL;
    }
    PySetObject *base = &set->base;
    while (self->position <= base->mask) {
        setentry *entry = &base->table[self->position++];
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
    size_t remaining = self->set != NULL && self->version == self->set->version ?
        self->remaining : 0;
    return PyLong_FromSize_t(remaining);
}

static PyMethodDef setiter_methods[] = {
    {"__length_hint__", (PyCFunction)setiter_length_hint, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject IdentitySetIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.identityset_iterator",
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
    iterator->remaining = self->base.used;
    iterator->version = self->version;
    PyObject_GC_Track(iterator);
    return (PyObject *)iterator;
}

static PyObject *
set_repr(IdentitySetObject *self)
{
    PyObject *op = (PyObject *)self;
    int entered = Py_ReprEnter(op);
    if (entered != 0) {
        return entered < 0 ? NULL : PyUnicode_FromString("...");
    }
    PyObject *name = PyType_GetName(Py_TYPE(self));
    PyObject *result = NULL;
    if (name != NULL) {
        if (self->base.used == 0) {
            result = PyUnicode_FromFormat("%U()", name);
        }
        else {
            PyObject *items = PySequence_List(op);
            if (items != NULL) {
                result = PyUnicode_FromFormat("%U(%R)", name, items);
                Py_DECREF(items);
            }
        }
        Py_DECREF(name);
    }
    Py_ReprLeave(op);
    return result;
}

static PyObject *
set_reduce(PyObject *self, PyObject *ignored)
{
    PyObject *items = PySequence_List(self);
    if (items == NULL) {
        return NULL;
    }
    PyObject *attributes = PyObject_CallMethod(self, "__getstate__", NULL);
    PyObject *state = attributes == NULL ? NULL : PyTuple_Pack(2, items, attributes);
    Py_DECREF(items);
    Py_XDECREF(attributes);
    if (state == NULL) {
        return NULL;
    }
    PyObject *args = PyTuple_New(0);
    PyObject *result = args == NULL ? NULL : PyTuple_Pack(3, Py_TYPE(self), args, state);
    Py_XDECREF(args);
    Py_DECREF(state);
    return result;
}

static PyObject *
set_setstate(PyObject *self, PyObject *state)
{
    PyObject *members, *attributes, *slots = Py_None;
    if (!PyArg_UnpackTuple(state, "__setstate__", 2, 2, &members, &attributes)) {
        return NULL;
    }
    if (PyTuple_Check(attributes) &&
        !PyArg_UnpackTuple(attributes, "__setstate__", 2, 2, &attributes, &slots)) {
        return NULL;
    }
    if (slots != Py_None && !PyDict_Check(slots)) {
        PyErr_SetString(PyExc_TypeError, "invalid slot state for IdentitySet");
        return NULL;
    }
    if (set_update_from((IdentitySetObject *)self, members) < 0 ||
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
    return (PyObject *)combine_iterables(self, args, SET_UNION);
}

static PyObject *
set_intersection(IdentitySetObject *self, PyObject *args)
{
    return (PyObject *)combine_iterables(self, args, SET_INTERSECTION);
}

static PyObject *
set_intersection_update(IdentitySetObject *self, PyObject *args)
{
    return finish_update(self, combine_iterables(self, args, SET_INTERSECTION));
}

static PyObject *
set_difference(IdentitySetObject *self, PyObject *args)
{
    return (PyObject *)combine_iterables(self, args, SET_DIFFERENCE);
}

static PyObject *
set_difference_update(IdentitySetObject *self, PyObject *args)
{
    return finish_update(self, combine_iterables(self, args, SET_DIFFERENCE));
}
static PyObject *
set_union_operator(PyObject *left, PyObject *right)
{
    return set_binary(left, right, SET_UNION, 0);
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
    {"__copy__", (PyCFunction)set_copy, METH_NOARGS, NULL},
    {"__reduce__", set_reduce, METH_NOARGS, NULL},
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
    .tp_weaklistoffset = offsetof(IdentitySetObject, base) + offsetof(PySetObject, weakreflist),
    .tp_new = set_new,
};

int
identity_set_ready(PyObject *module, PyObject *abc)
{
    if (PyType_Ready(&IdentitySetIteratorType) < 0 || PyModule_AddType(module, &IdentitySetType) < 0) {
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
