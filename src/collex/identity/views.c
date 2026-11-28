/* Dictionary views adapted from CPython's Objects/dictobject.c.
   See LICENSE.cpython for the upstream license. */
#include "dict.h"

typedef struct {
    PyObject_HEAD
    IdentityDictObject *mapping;
} IdentityView;

typedef struct {
    PyObject_HEAD
    IdentityDictObject *mapping;
    Py_ssize_t position;
    Py_ssize_t remaining;
    uint64_t version;
    enum identity_view_kind kind;
    int reverse;
} IdentityIterator;

static PyTypeObject IdentityKeysType;
static PyTypeObject IdentityItemsType;
static PyTypeObject IdentityValuesType;

static int
iter_traverse(IdentityIterator *self, visitproc visit, void *arg)
{
    Py_VISIT(self->mapping);
    return 0;
}

static int
iter_clear(IdentityIterator *self)
{
    Py_CLEAR(self->mapping);
    return 0;
}

static void
iter_dealloc(IdentityIterator *self)
{
    PyObject_GC_UnTrack(self);
    iter_clear(self);
    PyObject_GC_Del(self);
}

static PyObject *
iter_next(IdentityIterator *self)
{
    IdentityDictObject *mapping = self->mapping;
    if (mapping == NULL) {
        return NULL;
    }
    if (mapping->_ma_watcher_tag != self->version) {
        PyErr_SetString(PyExc_RuntimeError, "IdentityDict changed during iteration");
        iter_clear(self);
        return NULL;
    }

    Py_ssize_t position = self->position;
    Py_ssize_t step = self->reverse ? -1 : 1;
    while (mapping->ma_keys != NULL && position >= 0 &&
           position < mapping->ma_keys->dk_nentries) {
        IdentityEntry entry = identity_entries(mapping->ma_keys)[position];
        position += step;
        if (entry.me_key == NULL) {
            continue;
        }
        self->position = position;
        --self->remaining;
        if (self->kind == IDENTITY_KEYS) {
            return Py_NewRef(entry.me_key);
        }
        if (self->kind == IDENTITY_VALUES) {
            return Py_NewRef(entry.me_value);
        }
        Py_INCREF(entry.me_key);
        Py_INCREF(entry.me_value);
        /* Allocation may run the GC. Own both references before it can run. */
        PyObject *pair = PyTuple_New(2);
        if (pair == NULL) {
            Py_DECREF(entry.me_key);
            Py_DECREF(entry.me_value);
            return NULL;
        }
        PyTuple_SET_ITEM(pair, 0, entry.me_key);
        PyTuple_SET_ITEM(pair, 1, entry.me_value);
        return pair;
    }
    iter_clear(self);
    return NULL;
}

static PyObject *
iter_length_hint(IdentityIterator *self, PyObject *ignored)
{
    Py_ssize_t length = 0;
    if (self->mapping != NULL && self->mapping->_ma_watcher_tag == self->version) {
        length = self->remaining;
    }
    return PyLong_FromSsize_t(length);
}

static PyMethodDef iter_methods[] = {
    {"__length_hint__", (PyCFunction)iter_length_hint, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject IdentityIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_iterator",
    .tp_basicsize = sizeof(IdentityIterator),
    .tp_dealloc = (destructor)iter_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iter_traverse,
    .tp_clear = (inquiry)iter_clear,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = (iternextfunc)iter_next,
    .tp_methods = iter_methods,
};

PyObject *
identity_iter_new(IdentityDictObject *mapping, enum identity_view_kind kind, int reverse)
{
    IdentityIterator *self = PyObject_GC_New(IdentityIterator, &IdentityIteratorType);
    if (self == NULL) {
        return NULL;
    }
    self->mapping = (IdentityDictObject *)Py_NewRef(mapping);
    Py_ssize_t nentries = mapping->ma_keys == NULL ? 0 : mapping->ma_keys->dk_nentries;
    self->position = reverse ? nentries - 1 : 0;
    self->remaining = mapping->ma_used;
    self->version = mapping->_ma_watcher_tag;
    self->kind = kind;
    self->reverse = reverse;
    PyObject_GC_Track(self);
    return (PyObject *)self;
}

static int
view_traverse(IdentityView *self, visitproc visit, void *arg)
{
    Py_VISIT(self->mapping);
    return 0;
}

static int
view_clear(IdentityView *self)
{
    Py_CLEAR(self->mapping);
    return 0;
}

static void
view_dealloc(IdentityView *self)
{
    PyObject_GC_UnTrack(self);
    view_clear(self);
    PyObject_GC_Del(self);
}

static Py_ssize_t
view_length(IdentityView *self)
{
    return self->mapping == NULL ? 0 : self->mapping->ma_used;
}

static enum identity_view_kind
view_kind(IdentityView *self)
{
    if (Py_IS_TYPE(self, &IdentityKeysType)) {
        return IDENTITY_KEYS;
    }
    if (Py_IS_TYPE(self, &IdentityItemsType)) {
        return IDENTITY_ITEMS;
    }
    return IDENTITY_VALUES;
}

static PyObject *
view_iter(IdentityView *self)
{
    return identity_iter_new(self->mapping, view_kind(self), 0);
}

static PyObject *
view_reversed(IdentityView *self, PyObject *ignored)
{
    return identity_iter_new(self->mapping, view_kind(self), 1);
}

static PyObject *
view_mapping(IdentityView *self, void *closure)
{
    return PyDictProxy_New((PyObject *)self->mapping);
}

static PyObject *
view_repr(IdentityView *self)
{
    int entered = Py_ReprEnter((PyObject *)self);
    if (entered < 0) {
        return NULL;
    }
    if (entered) {
        return PyUnicode_FromString("...");
    }
    PyObject *list = PySequence_List((PyObject *)self);
    PyObject *name = list == NULL ? NULL : PyType_GetName(Py_TYPE(self));
    PyObject *result = name == NULL ? NULL : PyUnicode_FromFormat("%U(%R)", name, list);
    Py_XDECREF(name);
    Py_XDECREF(list);
    Py_ReprLeave((PyObject *)self);
    return result;
}

static int
keys_contains(IdentityView *self, PyObject *key)
{
    return self->mapping == NULL ? 0 : PySequence_Contains((PyObject *)self->mapping, key);
}

static int
items_contains(IdentityView *self, PyObject *item)
{
    if (self->mapping == NULL || !PyTuple_Check(item) || PyTuple_GET_SIZE(item) != 2) {
        return 0;
    }
    PyObject *key = PyTuple_GET_ITEM(item, 0);
    PyObject *value = PyObject_GetItem((PyObject *)self->mapping, key);
    if (value == NULL) {
        if (PyErr_ExceptionMatches(PyExc_KeyError)) {
            PyErr_Clear();
            return 0;
        }
        return -1;
    }
    int same = PyObject_RichCompareBool(value, PyTuple_GET_ITEM(item, 1), Py_EQ);
    Py_DECREF(value);
    return same;
}

static int
identity_set_view(PyObject *op)
{
    return Py_IS_TYPE(op, &IdentityKeysType) || Py_IS_TYPE(op, &IdentityItemsType);
}

static int
set_like(PyObject *op)
{
    return identity_set_view(op) || PyAnySet_Check(op) ||
           PyObject_TypeCheck(op, &PyDictKeys_Type) || PyObject_TypeCheck(op, &PyDictItems_Type);
}

static int
contains_all(PyObject *container, PyObject *iterable, int expected)
{
    PyObject *iterator = PyObject_GetIter(iterable);
    if (iterator == NULL) {
        return -1;
    }
    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(iterator, &item)) > 0) {
        int found = PySequence_Contains(container, item);
        Py_DECREF(item);
        if (found < 0 || found != expected) {
            Py_DECREF(iterator);
            return found < 0 ? -1 : 0;
        }
    }
    Py_DECREF(iterator);
    return status < 0 ? -1 : 1;
}

static PyObject *
view_richcompare(PyObject *left, PyObject *right, int op)
{
    if (!set_like(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    Py_ssize_t a = PyObject_Size(left), b = PyObject_Size(right);
    if (a < 0 || b < 0) {
        return NULL;
    }
    int result;
    switch (op) {
        case Py_EQ:
        case Py_NE:
            result = a == b ? contains_all(right, left, 1) : 0;
            if (result >= 0 && op == Py_NE) {
                result = !result;
            }
            break;
        case Py_LT:
        case Py_LE:
            result = (op == Py_LT ? a < b : a <= b) ? contains_all(right, left, 1) : 0;
            break;
        case Py_GT:
        case Py_GE:
            result = (op == Py_GT ? a > b : a >= b) ? contains_all(left, right, 1) : 0;
            break;
        default:
            Py_RETURN_NOTIMPLEMENTED;
    }
    return result < 0 ? NULL : PyBool_FromLong(result);
}

static PyObject *
view_isdisjoint(PyObject *self, PyObject *other)
{
    int result = contains_all(self, other, 0);
    return result < 0 ? NULL : PyBool_FromLong(result);
}

static PyObject *
view_intersection(PyObject *left, PyObject *right)
{
    if (!identity_set_view(left)) {
        PyObject *swap = left;
        left = right;
        right = swap;
    }
    PyObject *iterator = PyObject_GetIter(right);
    if (iterator == NULL) {
        return NULL;
    }
    PyObject *result = PySet_New(NULL);
    if (result == NULL) {
        Py_DECREF(iterator);
        return NULL;
    }
    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(iterator, &item)) > 0) {
        int found = PySequence_Contains(left, item);
        status = found == 1 ? PySet_Add(result, item) : found;
        Py_DECREF(item);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(iterator);
    if (status < 0) {
        Py_CLEAR(result);
    }
    return result;
}

static PyObject *
view_set_update(PyObject *left, PyObject *right, const char *method)
{
    PyObject *result = PySet_New(left);
    if (result == NULL) {
        return NULL;
    }
    PyObject *updated = PyObject_CallMethod(result, method, "O", right);
    if (updated == NULL) {
        Py_CLEAR(result);
    }
    Py_XDECREF(updated);
    return result;
}

static PyObject *
view_union(PyObject *left, PyObject *right)
{
    return view_set_update(left, right, "update");
}

static PyObject *
view_difference(PyObject *left, PyObject *right)
{
    return view_set_update(left, right, "difference_update");
}

/* Compare common entries before hashing any results. Equal pairs can
   cancel even if their key or value is unhashable. */
static int
items_xor_update(PyObject *result, IdentityDictObject *remaining, IdentityView *right)
{
    PyObject *iterator = identity_iter_new(right->mapping, IDENTITY_ITEMS, 0);
    if (iterator == NULL) {
        return -1;
    }

    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(iterator, &item)) > 0) {
        PyObject *key = PyTuple_GET_ITEM(item, 0);
        PyObject *match = identity_value_ref(remaining, key);
        int equal = 0;
        if (match != NULL) {
            equal = PyObject_RichCompareBool(match, PyTuple_GET_ITEM(item, 1), Py_EQ);
            Py_DECREF(match);
        }
        if (equal < 0) {
            status = -1;
        }
        else {
            status = equal ? identity_remove(remaining, key) : PySet_Add(result, item);
        }
        Py_DECREF(item);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(iterator);
    return status;
}

static PyObject *
items_xor(IdentityView *left, IdentityView *right)
{
    IdentityDictObject *remaining = identity_copy_exact(left->mapping);
    if (remaining == NULL) {
        return NULL;
    }
    PyObject *result = PySet_New(NULL);
    if (result != NULL) {
        if (items_xor_update(result, remaining, right) < 0) {
            Py_CLEAR(result);
        }
        else {
            PyObject *entries = identity_iter_new(remaining, IDENTITY_ITEMS, 0);
            PyObject *updated = entries == NULL ? NULL :
                PyObject_CallMethod(result, "update", "O", entries);
            if (updated == NULL) {
                Py_CLEAR(result);
            }
            Py_XDECREF(updated);
            Py_XDECREF(entries);
        }
    }
    Py_DECREF(remaining);
    return result;
}

static PyObject *
view_symmetric_difference(PyObject *left, PyObject *right)
{
    if (Py_IS_TYPE(left, &IdentityItemsType) && Py_IS_TYPE(right, &IdentityItemsType)) {
        return items_xor((IdentityView *)left, (IdentityView *)right);
    }
    return view_set_update(left, right, "symmetric_difference_update");
}

static PyNumberMethods view_number = {
    .nb_and = view_intersection,
    .nb_or = view_union,
    .nb_subtract = view_difference,
    .nb_xor = view_symmetric_difference,
};

static PySequenceMethods keys_sequence = {
    .sq_length = (lenfunc)view_length,
    .sq_contains = (objobjproc)keys_contains,
};

static PySequenceMethods items_sequence = {
    .sq_length = (lenfunc)view_length,
    .sq_contains = (objobjproc)items_contains,
};

static PySequenceMethods values_sequence = {
    .sq_length = (lenfunc)view_length,
};

static PyMethodDef set_view_methods[] = {
    {"__reversed__", (PyCFunction)view_reversed, METH_NOARGS, NULL},
    {"isdisjoint", view_isdisjoint, METH_O, NULL},
    {NULL},
};

static PyMethodDef values_methods[] = {
    {"__reversed__", (PyCFunction)view_reversed, METH_NOARGS, NULL},
    {NULL},
};

static PyGetSetDef view_getset[] = {
    {"mapping", (getter)view_mapping, NULL, "read-only proxy for the mapping", NULL},
    {NULL},
};

static PyTypeObject IdentityKeysType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_keys",
    .tp_basicsize = sizeof(IdentityView),
    .tp_dealloc = (destructor)view_dealloc,
    .tp_repr = (reprfunc)view_repr,
    .tp_as_number = &view_number,
    .tp_as_sequence = &keys_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)view_traverse,
    .tp_clear = (inquiry)view_clear,
    .tp_richcompare = view_richcompare,
    .tp_iter = (getiterfunc)view_iter,
    .tp_methods = set_view_methods,
    .tp_getset = view_getset,
};

static PyTypeObject IdentityItemsType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_items",
    .tp_basicsize = sizeof(IdentityView),
    .tp_dealloc = (destructor)view_dealloc,
    .tp_repr = (reprfunc)view_repr,
    .tp_as_number = &view_number,
    .tp_as_sequence = &items_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)view_traverse,
    .tp_clear = (inquiry)view_clear,
    .tp_richcompare = view_richcompare,
    .tp_iter = (getiterfunc)view_iter,
    .tp_methods = set_view_methods,
    .tp_getset = view_getset,
};

static PyTypeObject IdentityValuesType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_values",
    .tp_basicsize = sizeof(IdentityView),
    .tp_dealloc = (destructor)view_dealloc,
    .tp_repr = (reprfunc)view_repr,
    .tp_as_sequence = &values_sequence,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)view_traverse,
    .tp_clear = (inquiry)view_clear,
    .tp_iter = (getiterfunc)view_iter,
    .tp_methods = values_methods,
    .tp_getset = view_getset,
};

PyObject *
identity_view_new(IdentityDictObject *mapping, enum identity_view_kind kind)
{
    PyTypeObject *types[] = {&IdentityKeysType, &IdentityItemsType, &IdentityValuesType};
    IdentityView *view = PyObject_GC_New(IdentityView, types[kind]);
    if (view != NULL) {
        view->mapping = (IdentityDictObject *)Py_NewRef(mapping);
        PyObject_GC_Track(view);
    }
    return (PyObject *)view;
}

int
identity_views_ready(PyObject *abc)
{
    if (PyType_Ready(&IdentityIteratorType) < 0) {
        return -1;
    }
    struct {
        PyTypeObject *type;
        const char *name;
    } registrations[] = {
        {&IdentityKeysType, "KeysView"},
        {&IdentityItemsType, "ItemsView"},
        {&IdentityValuesType, "ValuesView"},
    };
    for (size_t i = 0; i < Py_ARRAY_LENGTH(registrations); ++i) {
        PyTypeObject *type = registrations[i].type;
        if (PyType_Ready(type) < 0) {
            return -1;
        }
        PyObject *base = PyObject_GetAttrString(abc, registrations[i].name);
        if (base == NULL) {
            return -1;
        }
        PyObject *result = PyObject_CallMethod(base, "register", "O", type);
        Py_DECREF(base);
        if (result == NULL) {
            return -1;
        }
        Py_DECREF(result);
    }
    return 0;
}
