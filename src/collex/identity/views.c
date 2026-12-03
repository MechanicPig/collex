/* Dictionary views adapted from CPython's Objects/dictobject.c.
   See LICENSE.cpython for the upstream license. */
#include "dict.h"
#include "../iteritems.h"
#include "set.h"

typedef struct {
    PyObject_HEAD
    IdentityDictObject *dv_dict;
} IdentityDictView;

typedef struct {
    PyObject_HEAD
    IdentityDictObject *di_dict;
    PyObject *di_result;
    Py_ssize_t di_pos;
    Py_ssize_t len;
    uint64_t di_version;
    enum iddictview_kind di_kind;
    int di_reverse;
} IdentityDictIterator;

static PyTypeObject IdentityKeysType;
static PyTypeObject IdentityItemsType;
static PyTypeObject IdentityValuesType;

static int
iddictiter_traverse(IdentityDictIterator *it, visitproc visit, void *arg)
{
    Py_VISIT(it->di_dict);
    Py_VISIT(it->di_result);
    return 0;
}

static int
iddictiter_clear(IdentityDictIterator *it)
{
    Py_CLEAR(it->di_dict);
    Py_CLEAR(it->di_result);
    return 0;
}

static void
iddictiter_dealloc(IdentityDictIterator *it)
{
    PyObject_GC_UnTrack(it);
    iddictiter_clear(it);
    PyObject_GC_Del(it);
}

static PyObject *
iddictiter_iternext(IdentityDictIterator *it)
{
    IdentityDictObject *mapping = it->di_dict;
    if (mapping == NULL) {
        return NULL;
    }
    if (mapping->version != it->di_version) {
        PyErr_SetString(PyExc_RuntimeError, "IdentityDict changed during iteration");
        Py_CLEAR(it->di_dict);
        return NULL;
    }

    Py_ssize_t position = it->di_pos;
    Py_ssize_t step = it->di_reverse ? -1 : 1;
    while (mapping->ma_keys != NULL && position >= 0 &&
           position < mapping->ma_keys->dk_nentries) {
        IdentityDictEntry entry = iddict_entries(mapping->ma_keys)[position];
        position += step;
        if (entry.me_key == NULL) {
            continue;
        }
        it->di_pos = position;
        --it->len;
        if (it->di_kind == IDDICT_KEYS) {
            return Py_NewRef(entry.me_key);
        }
        if (it->di_kind == IDDICT_VALUES) {
            return Py_NewRef(entry.me_value);
        }
        return itemsiter_result(it->di_result, Py_NewRef(entry.me_key),
                                Py_NewRef(entry.me_value));
    }
    Py_CLEAR(it->di_dict);
    return NULL;
}

static PyObject *
iddictiter_length_hint(IdentityDictIterator *it, PyObject *Py_UNUSED(ignored))
{
    Py_ssize_t length = 0;
    if (it->di_dict != NULL && it->di_dict->version == it->di_version) {
        length = it->len;
    }
    return PyLong_FromSsize_t(length);
}

static PyTypeObject IdentityIteratorType;

static PyObject *
iddictiter_reduce(IdentityDictIterator *it, PyObject *Py_UNUSED(ignored))
{
    IdentityDictIterator *snapshot =
        PyObject_GC_New(IdentityDictIterator, &IdentityIteratorType);
    if (snapshot == NULL) {
        return NULL;
    }
    snapshot->di_dict = (IdentityDictObject *)Py_XNewRef(it->di_dict);
    snapshot->di_result = Py_XNewRef(it->di_result);
    snapshot->di_pos = it->di_pos;
    snapshot->len = it->len;
    snapshot->di_version = it->di_version;
    snapshot->di_kind = it->di_kind;
    snapshot->di_reverse = it->di_reverse;
    PyObject_GC_Track(snapshot);
    PyObject *items = PySequence_List((PyObject *)snapshot);
    Py_DECREF(snapshot);
    if (items == NULL) {
        return NULL;
    }
    PyObject *iter = PyImport_ImportModuleAttrString("builtins", "iter");
    if (iter == NULL) {
        Py_DECREF(items);
        return NULL;
    }
    return Py_BuildValue("N(N)", iter, items);
}

static PyMethodDef iddictiter_methods[] = {
    {"__length_hint__", (PyCFunction)iddictiter_length_hint, METH_NOARGS, NULL},
    {"__reduce__", (PyCFunction)iddictiter_reduce, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject IdentityIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_iterator",
    .tp_basicsize = sizeof(IdentityDictIterator),
    .tp_dealloc = (destructor)iddictiter_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddictiter_traverse,
    .tp_clear = (inquiry)iddictiter_clear,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = (iternextfunc)iddictiter_iternext,
    .tp_methods = iddictiter_methods,
};

PyObject *
iddictiter_new(IdentityDictObject *mapping, enum iddictview_kind kind, int reverse)
{
    PyObject *result = NULL;
    if (kind == IDDICT_ITEMS) {
        result = _PyTuple_FromPair(Py_None, Py_None);
        if (result == NULL) {
            return NULL;
        }
    }
    IdentityDictIterator *it = PyObject_GC_New(IdentityDictIterator, &IdentityIteratorType);
    if (it == NULL) {
        Py_XDECREF(result);
        return NULL;
    }
    it->di_dict = (IdentityDictObject *)Py_NewRef(mapping);
    it->di_result = result;
    Py_ssize_t nentries = mapping->ma_keys == NULL ? 0 : mapping->ma_keys->dk_nentries;
    it->di_pos = reverse ? nentries - 1 : 0;
    it->len = mapping->ma_used;
    it->di_version = mapping->version;
    it->di_kind = kind;
    it->di_reverse = reverse;
    PyObject_GC_Track(it);
    return (PyObject *)it;
}

static int
iddictview_traverse(IdentityDictView *self, visitproc visit, void *arg)
{
    Py_VISIT(self->dv_dict);
    return 0;
}

static int
iddictview_clear(IdentityDictView *self)
{
    Py_CLEAR(self->dv_dict);
    return 0;
}

static void
iddictview_dealloc(IdentityDictView *self)
{
    PyObject_GC_UnTrack(self);
    iddictview_clear(self);
    PyObject_GC_Del(self);
}

static Py_ssize_t
iddictview_length(IdentityDictView *self)
{
    return self->dv_dict == NULL ? 0 : self->dv_dict->ma_used;
}

static enum iddictview_kind
iddictview_kind(IdentityDictView *self)
{
    if (Py_IS_TYPE(self, &IdentityKeysType)) {
        return IDDICT_KEYS;
    }
    if (Py_IS_TYPE(self, &IdentityItemsType)) {
        return IDDICT_ITEMS;
    }
    return IDDICT_VALUES;
}

static PyObject *
iddictview_iter(IdentityDictView *self)
{
    return iddictiter_new(self->dv_dict, iddictview_kind(self), 0);
}

static PyObject *
iddictview_reversed(IdentityDictView *self, PyObject *Py_UNUSED(ignored))
{
    return iddictiter_new(self->dv_dict, iddictview_kind(self), 1);
}

static PyObject *
iddictview_mapping(IdentityDictView *self, void *closure)
{
    return PyDictProxy_New((PyObject *)self->dv_dict);
}

static PyObject *
iddictview_repr(IdentityDictView *self)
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
iddictkeys_contains(IdentityDictView *self, PyObject *key)
{
    return iddict_contains_key(self->dv_dict, key);
}

/* Look up the key by identity and hold the value across Python equality. */
static int
iddictitems_match(IdentityDictObject *mapping, PyObject *item)
{
    if (!PyTuple_Check(item) || PyTuple_GET_SIZE(item) != 2) {
        return 0;
    }
    PyObject *key = PyTuple_GET_ITEM(item, 0);
    PyObject *value = iddict_value_ref(mapping, key);
    if (value == NULL) {
        return 0;
    }
    int same = PyObject_RichCompareBool(value, PyTuple_GET_ITEM(item, 1), Py_EQ);
    Py_DECREF(value);
    return same;
}

static int
iddictitems_contains(IdentityDictView *self, PyObject *item)
{
    return iddictitems_match(self->dv_dict, item);
}

static int
iddictview_is_set(PyObject *op)
{
    return Py_IS_TYPE(op, &IdentityKeysType) || Py_IS_TYPE(op, &IdentityItemsType);
}

int
iddictkeys_check(PyObject *op)
{
    return Py_IS_TYPE(op, &IdentityKeysType);
}

IdentityDictObject *
iddictkeys_mapping(PyObject *op)
{
    return ((IdentityDictView *)op)->dv_dict;
}

static int
iddictitems_all_match(PyObject *container, PyObject *iterable, int expected)
{
    PyObject *it = PyObject_GetIter(iterable);
    if (it == NULL) {
        return -1;
    }
    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(it, &item)) > 0) {
        int found = PySequence_Contains(container, item);
        Py_DECREF(item);
        if (found < 0 || found != expected) {
            Py_DECREF(it);
            return found < 0 ? -1 : 0;
        }
    }
    Py_DECREF(it);
    return status < 0 ? -1 : 1;
}

static PyObject *
iddictitems_richcompare(PyObject *left, PyObject *right, int op)
{
    if (!Py_IS_TYPE(right, &IdentityItemsType)) {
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
            result = a == b ? iddictitems_all_match(right, left, 1) : 0;
            if (result >= 0 && op == Py_NE) {
                result = !result;
            }
            break;
        case Py_LT:
        case Py_LE:
            result = (op == Py_LT ? a < b : a <= b) ? iddictitems_all_match(right, left, 1) : 0;
            break;
        case Py_GT:
        case Py_GE:
            result = (op == Py_GT ? a > b : a >= b) ? iddictitems_all_match(left, right, 1) : 0;
            break;
        default:
            Py_RETURN_NOTIMPLEMENTED;
    }
    return result < 0 ? NULL : PyBool_FromLong(result);
}

static PyObject *
iddictitems_isdisjoint(PyObject *self, PyObject *other)
{
    int result = iddictitems_all_match(self, other, 0);
    return result < 0 ? NULL : PyBool_FromLong(result);
}

static PyObject *
iddictitems_select(PyObject *view, PyObject *iterable, int expected)
{
    PyObject *it = PyObject_GetIter(iterable);
    if (it == NULL) {
        return NULL;
    }
    PyObject *result = PySet_New(NULL);
    if (result == NULL) {
        Py_DECREF(it);
        return NULL;
    }
    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(it, &item)) > 0) {
        int found = PySequence_Contains(view, item);
        status = found == expected ? PySet_Add(result, item) : found;
        Py_DECREF(item);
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
iddictitems_and(PyObject *left, PyObject *right)
{
    if (iddictview_is_set(left)) {
        return iddictitems_select(left, right, 1);
    }
    return iddictitems_select(right, left, 1);
}

static PyObject *
iddictitems_or(PyObject *left, PyObject *right)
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

static int
iddictitems_cancel(IdentityDictObject *snapshot, enum iddictview_kind kind,
                   PyObject *other, IdentityDictObject *cancelled,
                   PyObject *result, int symmetric)
{
    PyObject *it = PyObject_GetIter(other);
    if (it == NULL) {
        return -1;
    }

    int items = kind == IDDICT_ITEMS;
    PyObject *item;
    int status;
    while ((status = PyIter_NextItem(it, &item)) > 0) {
        status = items ? iddictitems_match(snapshot, item) :
                         iddict_contains_key(snapshot, item);
        if (status == 1) {
            PyObject *key = items ? PyTuple_GET_ITEM(item, 0) : item;
            status = PyObject_SetItem((PyObject *)cancelled, key, Py_None);
        }
        else if (status == 0 && symmetric) {
            status = PySet_Add(result, item);
        }
        Py_DECREF(item);
        if (status < 0) {
            break;
        }
    }
    Py_DECREF(it);
    return status;
}

static int
iddictitems_add_survivors(IdentityDictObject *snapshot, enum iddictview_kind kind,
                         IdentityDictObject *cancelled, PyObject *result)
{
    IdentityDictKeysObject *keys = snapshot->ma_keys;
    if (keys == NULL) {
        return 0;
    }
    IdentityDictEntry *entries = iddict_entries(keys);
    for (Py_ssize_t i = 0; i < keys->dk_nentries; ++i) {
        PyObject *key = entries[i].me_key;
        if (key == NULL || iddict_contains_key(cancelled, key)) {
            continue;
        }
        PyObject *item = kind == IDDICT_ITEMS ? PyTuple_Pack(2, key, entries[i].me_value) :
                                                 Py_NewRef(key);
        if (item == NULL) {
            return -1;
        }
        int status = PySet_Add(result, item);
        Py_DECREF(item);
        if (status < 0) {
            return -1;
        }
    }
    return 0;
}

/* ItemsView subtraction and xor also handle a keys view in reflected calls.
   Snapshot the view before the other iterable or an equality callback can
   change it. Cancel by key identity and, for items, value equality. Only
   survivors need to be hashable as members of the resulting Python set.
   Iteration, value equality, and survivor hashing can all call Python. */
static PyObject *
iddictitems_subtract(IdentityDictView *view, PyObject *other, int symmetric)
{
    IdentityDictObject *snapshot = iddict_copy_exact(view->dv_dict);
    if (snapshot == NULL) {
        return NULL;
    }
    IdentityDictObject *cancelled =
        (IdentityDictObject *)PyObject_CallNoArgs((PyObject *)Py_TYPE(snapshot));
    if (cancelled == NULL) {
        Py_DECREF(snapshot);
        return NULL;
    }
    enum iddictview_kind kind = iddictview_kind(view);
    PyObject *result = PySet_New(NULL);
    if (result != NULL) {
        if (iddictitems_cancel(snapshot, kind, other, cancelled, result, symmetric) < 0 ||
            iddictitems_add_survivors(snapshot, kind, cancelled, result) < 0) {
            Py_CLEAR(result);
        }
    }
    Py_DECREF(cancelled);
    Py_DECREF(snapshot);
    return result;
}

static PyObject *
iddictitems_sub(PyObject *left, PyObject *right)
{
    if (iddictview_is_set(left)) {
        return iddictitems_subtract((IdentityDictView *)left, right, 0);
    }
    return iddictitems_select(right, left, 0);
}

static PyObject *
iddictitems_xor(PyObject *left, PyObject *right)
{
    if (iddictview_is_set(left)) {
        return iddictitems_subtract((IdentityDictView *)left, right, 1);
    }
    return iddictitems_subtract((IdentityDictView *)right, left, 1);
}

static PyNumberMethods iddictitems_as_number = {
    .nb_and = iddictitems_and,
    .nb_or = iddictitems_or,
    .nb_subtract = iddictitems_sub,
    .nb_xor = iddictitems_xor,
};

static PyNumberMethods iddictkeys_as_number = {
    .nb_and = idsetlike_intersection,
    .nb_or = idsetlike_union,
    .nb_subtract = idsetlike_difference,
    .nb_xor = idsetlike_symmetric_difference,
};

static PySequenceMethods iddictkeys_as_sequence = {
    .sq_length = (lenfunc)iddictview_length,
    .sq_contains = (objobjproc)iddictkeys_contains,
};

static PySequenceMethods iddictitems_as_sequence = {
    .sq_length = (lenfunc)iddictview_length,
    .sq_contains = (objobjproc)iddictitems_contains,
};

static PySequenceMethods iddictvalues_as_sequence = {
    .sq_length = (lenfunc)iddictview_length,
};

static PyMethodDef iddictkeys_methods[] = {
    {"__reversed__", (PyCFunction)iddictview_reversed, METH_NOARGS, NULL},
    {"isdisjoint", idsetlike_isdisjoint, METH_O, NULL},
    {NULL},
};

static PyMethodDef iddictitems_methods[] = {
    {"__reversed__", (PyCFunction)iddictview_reversed, METH_NOARGS, NULL},
    {"isdisjoint", iddictitems_isdisjoint, METH_O, NULL},
    {NULL},
};

static PyMethodDef iddictvalues_methods[] = {
    {"__reversed__", (PyCFunction)iddictview_reversed, METH_NOARGS, NULL},
    {NULL},
};

static PyGetSetDef iddictview_getset[] = {
    {"mapping", (getter)iddictview_mapping, NULL, "read-only proxy for the mapping", NULL},
    {NULL},
};

static PyTypeObject IdentityKeysType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_keys",
    .tp_basicsize = sizeof(IdentityDictView),
    .tp_dealloc = (destructor)iddictview_dealloc,
    .tp_repr = (reprfunc)iddictview_repr,
    .tp_as_number = &iddictkeys_as_number,
    .tp_as_sequence = &iddictkeys_as_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddictview_traverse,
    .tp_clear = (inquiry)iddictview_clear,
    .tp_richcompare = idsetlike_richcompare,
    .tp_iter = (getiterfunc)iddictview_iter,
    .tp_methods = iddictkeys_methods,
    .tp_getset = iddictview_getset,
};

static PyTypeObject IdentityItemsType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_items",
    .tp_basicsize = sizeof(IdentityDictView),
    .tp_dealloc = (destructor)iddictview_dealloc,
    .tp_repr = (reprfunc)iddictview_repr,
    .tp_as_number = &iddictitems_as_number,
    .tp_as_sequence = &iddictitems_as_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddictview_traverse,
    .tp_clear = (inquiry)iddictview_clear,
    .tp_richcompare = iddictitems_richcompare,
    .tp_iter = (getiterfunc)iddictview_iter,
    .tp_methods = iddictitems_methods,
    .tp_getset = iddictview_getset,
};

static PyTypeObject IdentityValuesType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.iddict_values",
    .tp_basicsize = sizeof(IdentityDictView),
    .tp_dealloc = (destructor)iddictview_dealloc,
    .tp_repr = (reprfunc)iddictview_repr,
    .tp_as_sequence = &iddictvalues_as_sequence,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)iddictview_traverse,
    .tp_clear = (inquiry)iddictview_clear,
    .tp_iter = (getiterfunc)iddictview_iter,
    .tp_methods = iddictvalues_methods,
    .tp_getset = iddictview_getset,
};

PyObject *
iddictview_new(IdentityDictObject *mapping, enum iddictview_kind kind)
{
    PyTypeObject *types[] = {&IdentityKeysType, &IdentityItemsType, &IdentityValuesType};
    IdentityDictView *view = PyObject_GC_New(IdentityDictView, types[kind]);
    if (view != NULL) {
        view->dv_dict = (IdentityDictObject *)Py_NewRef(mapping);
        PyObject_GC_Track(view);
    }
    return (PyObject *)view;
}

int
iddict_views_ready(PyObject *module)
{
    if (PyType_Ready(&IdentityIteratorType) < 0 ||
        PyModule_AddType(module, &IdentityKeysType) < 0 ||
        PyModule_AddType(module, &IdentityItemsType) < 0 ||
        PyModule_AddType(module, &IdentityValuesType) < 0) {
        return -1;
    }
    return 0;
}
