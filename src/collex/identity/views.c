/* Dictionary views adapted from CPython's Objects/dictobject.c.
   See LICENSE.cpython for the upstream license. */
#include "dict.h"
#include "set.h"

typedef struct {
    PyObject_HEAD
    IdentityDictObject *dv_dict;
} IdentityView;

typedef struct {
    PyObject_HEAD
    IdentityDictObject *di_dict;
    Py_ssize_t di_pos;
    Py_ssize_t len;
    uint64_t di_version;
    enum iddict_view_kind di_kind;
    int di_reverse;
} IdentityIterator;

static PyTypeObject IdentityKeysType;
static PyTypeObject IdentityItemsType;
static PyTypeObject IdentityValuesType;

static int
iddict_iter_traverse(IdentityIterator *self, visitproc visit, void *arg)
{
    Py_VISIT(self->di_dict);
    return 0;
}

static int
iddict_iter_clear(IdentityIterator *self)
{
    Py_CLEAR(self->di_dict);
    return 0;
}

static void
iddict_iter_dealloc(IdentityIterator *self)
{
    PyObject_GC_UnTrack(self);
    iddict_iter_clear(self);
    PyObject_GC_Del(self);
}

static PyObject *
iddict_iter_next(IdentityIterator *self)
{
    IdentityDictObject *mapping = self->di_dict;
    if (mapping == NULL) {
        return NULL;
    }
    if (mapping->_ma_watcher_tag != self->di_version) {
        PyErr_SetString(PyExc_RuntimeError, "IdentityDict changed during iteration");
        iddict_iter_clear(self);
        return NULL;
    }

    Py_ssize_t position = self->di_pos;
    Py_ssize_t step = self->di_reverse ? -1 : 1;
    while (mapping->ma_keys != NULL && position >= 0 &&
           position < mapping->ma_keys->dk_nentries) {
        IdentityEntry entry = iddict_entries(mapping->ma_keys)[position];
        position += step;
        if (entry.me_key == NULL) {
            continue;
        }
        self->di_pos = position;
        --self->len;
        if (self->di_kind == IDENTITY_KEYS) {
            return Py_NewRef(entry.me_key);
        }
        if (self->di_kind == IDENTITY_VALUES) {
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
    iddict_iter_clear(self);
    return NULL;
}

static PyObject *
iddict_iter_length_hint(IdentityIterator *self, PyObject *ignored)
{
    Py_ssize_t length = 0;
    if (self->di_dict != NULL && self->di_dict->_ma_watcher_tag == self->di_version) {
        length = self->len;
    }
    return PyLong_FromSsize_t(length);
}

static PyMethodDef iddict_iter_methods[] = {
    {"__length_hint__", (PyCFunction)iddict_iter_length_hint, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject IdentityIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_iterator",
    .tp_basicsize = sizeof(IdentityIterator),
    .tp_dealloc = (destructor)iddict_iter_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddict_iter_traverse,
    .tp_clear = (inquiry)iddict_iter_clear,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = (iternextfunc)iddict_iter_next,
    .tp_methods = iddict_iter_methods,
};

PyObject *
iddict_iter_new(IdentityDictObject *mapping, enum iddict_view_kind kind, int reverse)
{
    IdentityIterator *self = PyObject_GC_New(IdentityIterator, &IdentityIteratorType);
    if (self == NULL) {
        return NULL;
    }
    self->di_dict = (IdentityDictObject *)Py_NewRef(mapping);
    Py_ssize_t nentries = mapping->ma_keys == NULL ? 0 : mapping->ma_keys->dk_nentries;
    self->di_pos = reverse ? nentries - 1 : 0;
    self->len = mapping->ma_used;
    self->di_version = mapping->_ma_watcher_tag;
    self->di_kind = kind;
    self->di_reverse = reverse;
    PyObject_GC_Track(self);
    return (PyObject *)self;
}

static int
iddict_view_traverse(IdentityView *self, visitproc visit, void *arg)
{
    Py_VISIT(self->dv_dict);
    return 0;
}

static int
iddict_view_clear(IdentityView *self)
{
    Py_CLEAR(self->dv_dict);
    return 0;
}

static void
iddict_view_dealloc(IdentityView *self)
{
    PyObject_GC_UnTrack(self);
    iddict_view_clear(self);
    PyObject_GC_Del(self);
}

static Py_ssize_t
iddict_view_length(IdentityView *self)
{
    return self->dv_dict == NULL ? 0 : self->dv_dict->ma_used;
}

static enum iddict_view_kind
iddict_view_kind(IdentityView *self)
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
iddict_view_iter(IdentityView *self)
{
    return iddict_iter_new(self->dv_dict, iddict_view_kind(self), 0);
}

static PyObject *
iddict_view_reversed(IdentityView *self, PyObject *ignored)
{
    return iddict_iter_new(self->dv_dict, iddict_view_kind(self), 1);
}

static PyObject *
iddict_view_mapping(IdentityView *self, void *closure)
{
    return PyDictProxy_New((PyObject *)self->dv_dict);
}

static PyObject *
iddict_view_repr(IdentityView *self)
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
iddict_keys_contains(IdentityView *self, PyObject *key)
{
    return self->dv_dict == NULL ? 0 : PySequence_Contains((PyObject *)self->dv_dict, key);
}

static int
iddict_items_contains(IdentityView *self, PyObject *item)
{
    if (self->dv_dict == NULL || !PyTuple_Check(item) || PyTuple_GET_SIZE(item) != 2) {
        return 0;
    }
    PyObject *key = PyTuple_GET_ITEM(item, 0);
    PyObject *value = PyObject_GetItem((PyObject *)self->dv_dict, key);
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
iddict_is_set_view(PyObject *op)
{
    return Py_IS_TYPE(op, &IdentityKeysType) || Py_IS_TYPE(op, &IdentityItemsType);
}

int
iddict_keys_check(PyObject *op)
{
    return Py_IS_TYPE(op, &IdentityKeysType);
}

static int
iddict_set_like(PyObject *op)
{
    return Py_IS_TYPE(op, &IdentityItemsType) || PyAnySet_Check(op) ||
           PyObject_TypeCheck(op, &PyDictKeys_Type) || PyObject_TypeCheck(op, &PyDictItems_Type);
}

static int
iddict_contains_all(PyObject *container, PyObject *iterable, int expected)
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
iddict_compare_members(PyObject *left, PyObject *right, int op)
{
    Py_ssize_t a = PyObject_Size(left), b = PyObject_Size(right);
    if (a < 0 || b < 0) {
        return NULL;
    }
    int result;
    switch (op) {
        case Py_EQ:
        case Py_NE:
            result = a == b ? iddict_contains_all(right, left, 1) : 0;
            if (result >= 0 && op == Py_NE) {
                result = !result;
            }
            break;
        case Py_LT:
        case Py_LE:
            result = (op == Py_LT ? a < b : a <= b) ? iddict_contains_all(right, left, 1) : 0;
            break;
        case Py_GT:
        case Py_GE:
            result = (op == Py_GT ? a > b : a >= b) ? iddict_contains_all(left, right, 1) : 0;
            break;
        default:
            Py_RETURN_NOTIMPLEMENTED;
    }
    return result < 0 ? NULL : PyBool_FromLong(result);
}

static PyObject *
iddict_keys_richcompare(PyObject *left, PyObject *right, int op)
{
    if (!iddict_keys_check(right) && !idset_check(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return iddict_compare_members(left, right, op);
}

static PyObject *
iddict_items_richcompare(PyObject *left, PyObject *right, int op)
{
    if (!iddict_set_like(right)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    return iddict_compare_members(left, right, op);
}

static PyObject *
iddict_view_isdisjoint(PyObject *self, PyObject *other)
{
    int result = iddict_contains_all(self, other, 0);
    return result < 0 ? NULL : PyBool_FromLong(result);
}

static PyObject *
iddict_view_select(PyObject *view, PyObject *iterable, int expected)
{
    PyObject *iterator = PyObject_GetIter(iterable);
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
        int found = PySequence_Contains(view, item);
        status = found == expected ? PySet_Add(result, item) : found;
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
iddict_view_intersection(PyObject *left, PyObject *right)
{
    if (iddict_is_set_view(left)) {
        return iddict_view_select(left, right, 1);
    }
    return iddict_view_select(right, left, 1);
}

static PyObject *
iddict_view_union(PyObject *left, PyObject *right)
{
    PyObject *result = PySet_New(left);
    if (result == NULL) {
        return NULL;
    }
    PyObject *updated = PyObject_CallMethod(result, "update", "O", right);
    if (updated == NULL) {
        Py_CLEAR(result);
    }
    Py_XDECREF(updated);
    return result;
}

/* Cancel matches in an identity table before hashing the survivors. */
static int
iddict_view_cancel(IdentityView *view, PyObject *other, IdentityDictObject *remaining,
                   PyObject *result, int symmetric)
{
    PyObject *iterator = PyObject_GetIter(other);
    if (iterator == NULL) {
        return -1;
    }

    int items = iddict_view_kind(view) == IDENTITY_ITEMS;
    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(iterator, &item)) > 0) {
        status = PySequence_Contains((PyObject *)view, item);
        if (status == 1) {
            PyObject *key = items ? PyTuple_GET_ITEM(item, 0) : item;
            iddict_discard(remaining, key);
        }
        else if (status == 0 && symmetric) {
            status = PySet_Add(result, item);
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
iddict_view_subtract(IdentityView *view, PyObject *other, int symmetric)
{
    IdentityDictObject *remaining = iddict_copy_exact(view->dv_dict);
    if (remaining == NULL) {
        return NULL;
    }
    PyObject *result = PySet_New(NULL);
    if (result != NULL) {
        if (iddict_view_cancel(view, other, remaining, result, symmetric) < 0) {
            Py_CLEAR(result);
        }
        else {
            PyObject *entries = iddict_iter_new(remaining, iddict_view_kind(view), 0);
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
iddict_view_difference(PyObject *left, PyObject *right)
{
    if (iddict_is_set_view(left)) {
        return iddict_view_subtract((IdentityView *)left, right, 0);
    }
    return iddict_view_select(right, left, 0);
}

static PyObject *
iddict_view_symmetric_difference(PyObject *left, PyObject *right)
{
    if (iddict_is_set_view(left)) {
        return iddict_view_subtract((IdentityView *)left, right, 1);
    }
    return iddict_view_subtract((IdentityView *)right, left, 1);
}

static PyNumberMethods iddict_items_number = {
    .nb_and = iddict_view_intersection,
    .nb_or = iddict_view_union,
    .nb_subtract = iddict_view_difference,
    .nb_xor = iddict_view_symmetric_difference,
};

static PyObject *
iddict_keys_intersection(PyObject *left, PyObject *right)
{
    return idset_iterable_binary(left, right, SET_INTERSECTION);
}

static PyObject *
iddict_keys_union(PyObject *left, PyObject *right)
{
    return idset_iterable_binary(left, right, SET_UNION);
}

static PyObject *
iddict_keys_difference(PyObject *left, PyObject *right)
{
    return idset_iterable_binary(left, right, SET_DIFFERENCE);
}

static PyObject *
iddict_keys_symmetric_difference(PyObject *left, PyObject *right)
{
    return idset_iterable_binary(left, right, SET_SYMMETRIC_DIFFERENCE);
}

static PyNumberMethods iddict_keys_number = {
    .nb_and = iddict_keys_intersection,
    .nb_or = iddict_keys_union,
    .nb_subtract = iddict_keys_difference,
    .nb_xor = iddict_keys_symmetric_difference,
};

static PySequenceMethods iddict_keys_sequence = {
    .sq_length = (lenfunc)iddict_view_length,
    .sq_contains = (objobjproc)iddict_keys_contains,
};

static PySequenceMethods iddict_items_sequence = {
    .sq_length = (lenfunc)iddict_view_length,
    .sq_contains = (objobjproc)iddict_items_contains,
};

static PySequenceMethods iddict_values_sequence = {
    .sq_length = (lenfunc)iddict_view_length,
};

static PyMethodDef iddict_set_view_methods[] = {
    {"__reversed__", (PyCFunction)iddict_view_reversed, METH_NOARGS, NULL},
    {"isdisjoint", iddict_view_isdisjoint, METH_O, NULL},
    {NULL},
};

static PyMethodDef iddict_values_methods[] = {
    {"__reversed__", (PyCFunction)iddict_view_reversed, METH_NOARGS, NULL},
    {NULL},
};

static PyGetSetDef iddict_view_getset[] = {
    {"mapping", (getter)iddict_view_mapping, NULL, "read-only proxy for the mapping", NULL},
    {NULL},
};

static PyTypeObject IdentityKeysType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_keys",
    .tp_basicsize = sizeof(IdentityView),
    .tp_dealloc = (destructor)iddict_view_dealloc,
    .tp_repr = (reprfunc)iddict_view_repr,
    .tp_as_number = &iddict_keys_number,
    .tp_as_sequence = &iddict_keys_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddict_view_traverse,
    .tp_clear = (inquiry)iddict_view_clear,
    .tp_richcompare = iddict_keys_richcompare,
    .tp_iter = (getiterfunc)iddict_view_iter,
    .tp_methods = iddict_set_view_methods,
    .tp_getset = iddict_view_getset,
};

static PyTypeObject IdentityItemsType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_items",
    .tp_basicsize = sizeof(IdentityView),
    .tp_dealloc = (destructor)iddict_view_dealloc,
    .tp_repr = (reprfunc)iddict_view_repr,
    .tp_as_number = &iddict_items_number,
    .tp_as_sequence = &iddict_items_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddict_view_traverse,
    .tp_clear = (inquiry)iddict_view_clear,
    .tp_richcompare = iddict_items_richcompare,
    .tp_iter = (getiterfunc)iddict_view_iter,
    .tp_methods = iddict_set_view_methods,
    .tp_getset = iddict_view_getset,
};

static PyTypeObject IdentityValuesType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_values",
    .tp_basicsize = sizeof(IdentityView),
    .tp_dealloc = (destructor)iddict_view_dealloc,
    .tp_repr = (reprfunc)iddict_view_repr,
    .tp_as_sequence = &iddict_values_sequence,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddict_view_traverse,
    .tp_clear = (inquiry)iddict_view_clear,
    .tp_iter = (getiterfunc)iddict_view_iter,
    .tp_methods = iddict_values_methods,
    .tp_getset = iddict_view_getset,
};

PyObject *
iddict_view_new(IdentityDictObject *mapping, enum iddict_view_kind kind)
{
    PyTypeObject *types[] = {&IdentityKeysType, &IdentityItemsType, &IdentityValuesType};
    IdentityView *view = PyObject_GC_New(IdentityView, types[kind]);
    if (view != NULL) {
        view->dv_dict = (IdentityDictObject *)Py_NewRef(mapping);
        PyObject_GC_Track(view);
    }
    return (PyObject *)view;
}

int
iddict_views_ready(PyObject *abc)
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
