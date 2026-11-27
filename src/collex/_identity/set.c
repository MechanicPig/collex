#include "table.h"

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

static IdentityTableObject *
set_new_empty(void)
{
    return (IdentityTableObject *)IdentitySetType.tp_alloc(&IdentitySetType, 0);
}

static int
set_update_from(IdentityTableObject *self, PyObject *source)
{
    if (source == (PyObject *)self) {
        return 0;
    }
    if (is_identity_set(source) && self->capacity == 0) {
        return identity_table_copy(self, (IdentityTableObject *)source);
    }
    PyObject *iterator = PyObject_GetIter(source);
    if (iterator == NULL) {
        return -1;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(iterator, &key)) > 0) {
        status = identity_table_add(self, key);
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
    IdentityTableObject *self = (IdentityTableObject *)op;
    identity_table_clear(self);
    return source == NULL ? 0 : set_update_from(self, source);
}

static PyObject *
set_copy(IdentityTableObject *self, PyObject *ignored)
{
    IdentityTableObject *result = set_new_empty();
    if (result != NULL && identity_table_copy(result, self) < 0) {
        Py_CLEAR(result);
    }
    return (PyObject *)result;
}

static IdentityTableObject *
as_identity_set(PyObject *other)
{
    if (is_identity_set(other)) {
        return (IdentityTableObject *)Py_NewRef(other);
    }
    IdentityTableObject *result = set_new_empty();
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
set_add(IdentityTableObject *self, PyObject *key)
{
    if (identity_table_add(self, key) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
set_discard(IdentityTableObject *self, PyObject *key)
{
    identity_table_discard(self, key);
    Py_RETURN_NONE;
}

static PyObject *
set_remove(IdentityTableObject *self, PyObject *key)
{
    if (identity_remove(self, key) < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
set_clear(IdentityTableObject *self, PyObject *ignored)
{
    identity_table_clear(self);
    Py_RETURN_NONE;
}

static PyObject *
set_pop(IdentityTableObject *self, PyObject *ignored)
{
    return identity_table_pop_key(self);
}

static PyObject *
set_update(IdentityTableObject *self, PyObject *args)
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
add_matching(IdentityTableObject *result, IdentityTableObject *source,
             IdentityTableObject *other, int include_matches)
{
    for (Py_ssize_t i = 0; i < source->nentries; ++i) {
        PyObject *key = source->entries[i].key;
        if (key != NULL &&
            identity_table_contains((PyObject *)other, key) == include_matches &&
            identity_table_add(result, key) < 0) {
            return -1;
        }
    }
    return 0;
}

static IdentityTableObject *
set_combine(IdentityTableObject *left, IdentityTableObject *right,
            enum set_operation operation)
{
    if (operation == SET_UNION) {
        IdentityTableObject *result = (IdentityTableObject *)set_copy(left, NULL);
        if (result != NULL && add_matching(result, right, left, 0) < 0) {
            Py_CLEAR(result);
        }
        return result;
    }

    IdentityTableObject *result = set_new_empty();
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
static IdentityTableObject *
collect_matches(IdentityTableObject *left, PyObject *other)
{
    PyObject *iterator = PyObject_GetIter(other);
    if (iterator == NULL) {
        return NULL;
    }
    IdentityTableObject *matches = set_new_empty();
    if (matches == NULL) {
        Py_DECREF(iterator);
        return NULL;
    }
    size_t version = left->version;
    PyObject *key;
    int status = 0;
    while (matches->used < left->used && (status = PyIter_NextItem(iterator, &key)) > 0) {
        if (identity_table_contains((PyObject *)left, key)) {
            status = identity_table_add(matches, key);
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

static IdentityTableObject *
combine_iterables(IdentityTableObject *self, PyObject *args, enum set_operation operation)
{
    IdentityTableObject *result = (IdentityTableObject *)set_copy(self, NULL);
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
            IdentityTableObject *right = is_identity_set(other) ?
                (IdentityTableObject *)Py_NewRef(other) : collect_matches(result, other);
            if (right == NULL) {
                Py_CLEAR(result);
                return NULL;
            }
            IdentityTableObject *next = set_combine(result, right, operation);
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
is_subset(IdentityTableObject *left, IdentityTableObject *right)
{
    if (left->used > right->used) {
        return 0;
    }
    for (Py_ssize_t i = 0; i < left->nentries; ++i) {
        PyObject *key = left->entries[i].key;
        if (key != NULL && !identity_table_contains((PyObject *)right, key)) {
            return 0;
        }
    }
    return 1;
}

/* Publish the replacement before releasing elements that may run finalizers. */
static void
replace_contents(IdentityTableObject *self, IdentityTableObject *replacement)
{
    if (self->used == replacement->used && is_subset(self, replacement)) {
        return;
    }
    Py_ssize_t *indices = self->indices;
    IdentityEntry *entries = self->entries;
    Py_ssize_t capacity = self->capacity;
    Py_ssize_t used = self->used;
    Py_ssize_t nentries = self->nentries;
    Py_ssize_t filled = self->filled;

    self->indices = replacement->indices;
    self->entries = replacement->entries;
    self->capacity = replacement->capacity;
    self->used = replacement->used;
    self->nentries = replacement->nentries;
    self->filled = replacement->filled;
    ++self->version;

    replacement->indices = indices;
    replacement->entries = entries;
    replacement->capacity = capacity;
    replacement->used = used;
    replacement->nentries = nentries;
    replacement->filled = filled;
}

static PyObject *
finish_update(IdentityTableObject *self, IdentityTableObject *result)
{
    if (result == NULL) {
        return NULL;
    }
    replace_contents(self, result);
    Py_DECREF(result);
    Py_RETURN_NONE;
}

static PyObject *
set_symmetric_difference(IdentityTableObject *self, PyObject *other)
{
    IdentityTableObject *right = as_identity_set(other);
    if (right == NULL) {
        return NULL;
    }
    IdentityTableObject *result = set_combine(self, right, SET_SYMMETRIC_DIFFERENCE);
    Py_DECREF(right);
    return (PyObject *)result;
}

static PyObject *
set_symmetric_difference_update(IdentityTableObject *self, PyObject *other)
{
    return finish_update(self, (IdentityTableObject *)set_symmetric_difference(self, other));
}

static PyObject *
set_issubset(IdentityTableObject *self, PyObject *other)
{
    if (is_identity_set(other)) {
        return PyBool_FromLong(is_subset(self, (IdentityTableObject *)other));
    }
    IdentityTableObject *matches = collect_matches(self, other);
    if (matches == NULL) {
        return NULL;
    }
    int result = matches->used == self->used;
    Py_DECREF(matches);
    return PyBool_FromLong(result);
}

static PyObject *
test_membership(IdentityTableObject *self, PyObject *other, int expected)
{
    PyObject *iterator = PyObject_GetIter(other);
    if (iterator == NULL) {
        return NULL;
    }
    PyObject *key;
    int status;
    while ((status = PyIter_NextItem(iterator, &key)) > 0) {
        int found = identity_table_contains((PyObject *)self, key);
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
set_issuperset(IdentityTableObject *self, PyObject *other)
{
    return test_membership(self, other, 1);
}

static PyObject *
set_isdisjoint(IdentityTableObject *self, PyObject *other)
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
        if (set_update_from((IdentityTableObject *)left, right) < 0) {
            return NULL;
        }
        return Py_NewRef(left);
    }
    IdentityTableObject *a = as_identity_set(left);
    if (a == NULL) {
        return NULL;
    }
    IdentityTableObject *b = as_identity_set(right);
    IdentityTableObject *result = b == NULL ? NULL : set_combine(a, b, operation);
    Py_XDECREF(b);
    Py_DECREF(a);
    if (result != NULL && inplace) {
        replace_contents((IdentityTableObject *)left, result);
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
    IdentityTableObject *a = (IdentityTableObject *)left;
    IdentityTableObject *b = as_identity_set(right);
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
    return ((IdentityTableObject *)op)->used;
}

static PyObject *
set_iter(IdentityTableObject *self)
{
    return identity_iter_new(self, IDENTITY_KEYS, 0);
}

static PyObject *
set_reversed(IdentityTableObject *self, PyObject *ignored)
{
    return identity_iter_new(self, IDENTITY_KEYS, 1);
}

static PyObject *
set_repr(IdentityTableObject *self)
{
    PyObject *op = (PyObject *)self;
    int entered = Py_ReprEnter(op);
    if (entered != 0) {
        return entered < 0 ? NULL : PyUnicode_FromString("...");
    }
    PyObject *name = PyType_GetName(Py_TYPE(self));
    PyObject *result = NULL;
    if (name != NULL) {
        if (self->used == 0) {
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
    if (set_update_from((IdentityTableObject *)self, members) < 0 ||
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
set_union(IdentityTableObject *self, PyObject *args)
{
    return (PyObject *)combine_iterables(self, args, SET_UNION);
}

static PyObject *
set_intersection(IdentityTableObject *self, PyObject *args)
{
    return (PyObject *)combine_iterables(self, args, SET_INTERSECTION);
}

static PyObject *
set_intersection_update(IdentityTableObject *self, PyObject *args)
{
    return finish_update(self, combine_iterables(self, args, SET_INTERSECTION));
}

static PyObject *
set_difference(IdentityTableObject *self, PyObject *args)
{
    return (PyObject *)combine_iterables(self, args, SET_DIFFERENCE);
}

static PyObject *
set_difference_update(IdentityTableObject *self, PyObject *args)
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
    {"__reversed__", (PyCFunction)set_reversed, METH_NOARGS, NULL},
    {"__setstate__", set_setstate, METH_O, NULL},
    {"__sizeof__", identity_table_sizeof, METH_NOARGS, "Size of the object and its table."},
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
    {"pop", (PyCFunction)set_pop, METH_NOARGS, "Remove and return the most recently added object."},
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
    .sq_contains = identity_table_contains,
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
    .tp_basicsize = sizeof(IdentityTableObject),
    .tp_dealloc = (destructor)identity_table_dealloc,
    .tp_repr = (reprfunc)set_repr,
    .tp_as_number = &set_number,
    .tp_as_sequence = &set_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_BASETYPE,
    .tp_doc = "Insertion-ordered mutable set whose objects are compared by identity.",
    .tp_traverse = (traverseproc)identity_table_traverse,
    .tp_clear = (inquiry)identity_table_clear,
    .tp_richcompare = set_compare,
    .tp_iter = (getiterfunc)set_iter,
    .tp_methods = set_methods,
    .tp_init = set_init,
    .tp_new = PyType_GenericNew,
};

int
identity_set_ready(PyObject *module, PyObject *abc)
{
    if (PyModule_AddType(module, &IdentitySetType) < 0) {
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
