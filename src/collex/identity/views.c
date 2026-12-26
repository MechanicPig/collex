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

static char iddictkeys_token;
static char iddictitems_token;

static int
iddictiter_traverse(IdentityDictIterator *it, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(it));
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
    PyTypeObject *type = Py_TYPE(it);
    PyObject_GC_UnTrack(it);
    iddictiter_clear(it);
    PyObject_GC_Del(it);
    Py_DECREF(type);
}

static PyObject *
iddictiter_iternext_lock_held(IdentityDictIterator *it)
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
iddictiter_iternext(IdentityDictIterator *it)
{
    IdentityDictObject *owner;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    owner = (IdentityDictObject *)Py_XNewRef(it->di_dict);
    Py_END_CRITICAL_SECTION();
    if (owner == NULL) {
        return NULL;
    }

    PyObject *result = NULL;
    Py_BEGIN_CRITICAL_SECTION2((PyObject *)it, (PyObject *)owner);
    if (it->di_dict != NULL) {
        result = iddictiter_iternext_lock_held(it);
    }
    Py_END_CRITICAL_SECTION2();
    Py_DECREF(owner);
    return result;
}

static PyObject *
iddictiter_length_hint(IdentityDictIterator *it, PyObject *Py_UNUSED(ignored))
{
    IdentityDictObject *mapping;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    mapping = (IdentityDictObject *)Py_XNewRef(it->di_dict);
    Py_END_CRITICAL_SECTION();
    Py_ssize_t length = 0;
    if (mapping != NULL) {
        Py_BEGIN_CRITICAL_SECTION2((PyObject *)it, (PyObject *)mapping);
        if (it->di_dict != NULL && mapping->version == it->di_version) {
            length = it->len;
        }
        Py_END_CRITICAL_SECTION2();
        Py_DECREF(mapping);
    }
    return PyLong_FromSsize_t(length);
}


static PyObject *
iddictiter_reduce(IdentityDictIterator *it, PyObject *Py_UNUSED(ignored))
{
    IdentityDictIterator *snapshot =
        PyObject_GC_New(IdentityDictIterator, Py_TYPE(it));
    if (snapshot == NULL) {
        return NULL;
    }
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    snapshot->di_dict = (IdentityDictObject *)Py_XNewRef(it->di_dict);
    snapshot->di_result = Py_XNewRef(it->di_result);
    snapshot->di_pos = it->di_pos;
    snapshot->len = it->len;
    snapshot->di_version = it->di_version;
    snapshot->di_kind = it->di_kind;
    snapshot->di_reverse = it->di_reverse;
    Py_END_CRITICAL_SECTION();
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

static PyType_Slot IdentityIteratorType_slots[] = {
    {Py_tp_dealloc, (void *)(destructor)iddictiter_dealloc},
    {Py_tp_traverse, (void *)(traverseproc)iddictiter_traverse},
    {Py_tp_clear, (void *)(inquiry)iddictiter_clear},
    {Py_tp_iter, (void *)PyObject_SelfIter},
    {Py_tp_iternext, (void *)(iternextfunc)iddictiter_iternext},
    {Py_tp_methods, (void *)iddictiter_methods},
    {0, NULL},
};

static PyType_Spec IdentityIteratorType_spec = {
    .name = "collex.iddict_iterator",
    .basicsize = sizeof(IdentityDictIterator),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
             Py_TPFLAGS_DISALLOW_INSTANTIATION | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = IdentityIteratorType_slots,
};

PyObject *
iddictiter_new(IdentityDictObject *mapping, enum iddictview_kind kind, int reverse)
{
    PyObject *result = NULL;
    if (kind == IDDICT_ITEMS) {
        result = itemsiter_pair_steal(Py_NewRef(Py_None), Py_NewRef(Py_None));
        if (result == NULL) {
            return NULL;
        }
    }
    IdentityDictIterator *it = PyObject_GC_New(IdentityDictIterator, identity_get_state((PyObject *)mapping)->dict_iter_type);
    if (it == NULL) {
        Py_XDECREF(result);
        return NULL;
    }
    it->di_dict = (IdentityDictObject *)Py_NewRef(mapping);
    it->di_result = result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)mapping);
    Py_ssize_t nentries = mapping->ma_keys == NULL ? 0 : mapping->ma_keys->dk_nentries;
    it->di_pos = reverse ? nentries - 1 : 0;
    it->len = mapping->ma_used;
    it->di_version = mapping->version;
    Py_END_CRITICAL_SECTION();
    it->di_kind = kind;
    it->di_reverse = reverse;
    PyObject_GC_Track(it);
    return (PyObject *)it;
}

static int
iddictview_traverse(IdentityDictView *self, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(self));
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
    PyTypeObject *type = Py_TYPE(self);
    PyObject_GC_UnTrack(self);
    iddictview_clear(self);
    PyObject_GC_Del(self);
    Py_DECREF(type);
}

static Py_ssize_t
iddictview_length(IdentityDictView *self)
{
    return iddict_size(self->dv_dict);
}

static enum iddictview_kind
iddictview_kind(IdentityDictView *self)
{
    if (PyType_GetSlot(Py_TYPE(self), Py_tp_token) == &iddictkeys_token) {
        return IDDICT_KEYS;
    }
    if (PyType_GetSlot(Py_TYPE(self), Py_tp_token) == &iddictitems_token) {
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
    return PyType_GetSlot(Py_TYPE(op), Py_tp_token) == &iddictkeys_token || PyType_GetSlot(Py_TYPE(op), Py_tp_token) == &iddictitems_token;
}

int
iddictkeys_check(PyObject *op)
{
    return PyType_GetSlot(Py_TYPE(op), Py_tp_token) == &iddictkeys_token;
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
    if (PyType_GetSlot(Py_TYPE(right), Py_tp_token) != &iddictitems_token) {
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

static PyType_Slot IdentityKeysType_slots[] = {
    {Py_tp_dealloc, (void *)(destructor)iddictview_dealloc},
    {Py_tp_repr, (void *)(reprfunc)iddictview_repr},
    {Py_nb_and, (void *)idsetlike_intersection},
    {Py_nb_or, (void *)idsetlike_union},
    {Py_nb_subtract, (void *)idsetlike_difference},
    {Py_nb_xor, (void *)idsetlike_symmetric_difference},
    {Py_sq_length, (void *)(lenfunc)iddictview_length},
    {Py_sq_contains, (void *)(objobjproc)iddictkeys_contains},
    {Py_tp_hash, (void *)PyObject_HashNotImplemented},
    {Py_tp_traverse, (void *)(traverseproc)iddictview_traverse},
    {Py_tp_clear, (void *)(inquiry)iddictview_clear},
    {Py_tp_richcompare, (void *)idsetlike_richcompare},
    {Py_tp_iter, (void *)(getiterfunc)iddictview_iter},
    {Py_tp_methods, (void *)iddictkeys_methods},
    {Py_tp_getset, (void *)iddictview_getset},
    {Py_tp_token, (void *)&iddictkeys_token},
    {0, NULL},
};

static PyType_Spec IdentityKeysType_spec = {
    .name = "collex.iddict_keys",
    .basicsize = sizeof(IdentityDictView),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
             Py_TPFLAGS_DISALLOW_INSTANTIATION | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = IdentityKeysType_slots,
};

static PyType_Slot IdentityItemsType_slots[] = {
    {Py_tp_dealloc, (void *)(destructor)iddictview_dealloc},
    {Py_tp_repr, (void *)(reprfunc)iddictview_repr},
    {Py_nb_and, (void *)iddictitems_and},
    {Py_nb_or, (void *)iddictitems_or},
    {Py_nb_subtract, (void *)iddictitems_sub},
    {Py_nb_xor, (void *)iddictitems_xor},
    {Py_sq_length, (void *)(lenfunc)iddictview_length},
    {Py_sq_contains, (void *)(objobjproc)iddictitems_contains},
    {Py_tp_hash, (void *)PyObject_HashNotImplemented},
    {Py_tp_traverse, (void *)(traverseproc)iddictview_traverse},
    {Py_tp_clear, (void *)(inquiry)iddictview_clear},
    {Py_tp_richcompare, (void *)iddictitems_richcompare},
    {Py_tp_iter, (void *)(getiterfunc)iddictview_iter},
    {Py_tp_methods, (void *)iddictitems_methods},
    {Py_tp_getset, (void *)iddictview_getset},
    {Py_tp_token, (void *)&iddictitems_token},
    {0, NULL},
};

static PyType_Spec IdentityItemsType_spec = {
    .name = "collex.iddict_items",
    .basicsize = sizeof(IdentityDictView),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
             Py_TPFLAGS_DISALLOW_INSTANTIATION | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = IdentityItemsType_slots,
};

static PyType_Slot IdentityValuesType_slots[] = {
    {Py_tp_dealloc, (void *)(destructor)iddictview_dealloc},
    {Py_tp_repr, (void *)(reprfunc)iddictview_repr},
    {Py_sq_length, (void *)(lenfunc)iddictview_length},
    {Py_tp_traverse, (void *)(traverseproc)iddictview_traverse},
    {Py_tp_clear, (void *)(inquiry)iddictview_clear},
    {Py_tp_iter, (void *)(getiterfunc)iddictview_iter},
    {Py_tp_methods, (void *)iddictvalues_methods},
    {Py_tp_getset, (void *)iddictview_getset},
    {0, NULL},
};

static PyType_Spec IdentityValuesType_spec = {
    .name = "collex.iddict_values",
    .basicsize = sizeof(IdentityDictView),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
             Py_TPFLAGS_DISALLOW_INSTANTIATION | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = IdentityValuesType_slots,
};

PyObject *
iddictview_new(IdentityDictObject *mapping, enum iddictview_kind kind)
{
    identity_state *state = identity_get_state((PyObject *)mapping);
    IdentityDictView *view = PyObject_GC_New(IdentityDictView, state->view_types[kind]);
    if (view != NULL) {
        view->dv_dict = (IdentityDictObject *)Py_NewRef(mapping);
        PyObject_GC_Track(view);
    }
    return (PyObject *)view;
}

int
iddict_views_ready(PyObject *module)
{
    identity_state *state = PyModule_GetState(module);
    state->dict_iter_type = (PyTypeObject *)PyType_FromModuleAndSpec(
        module, &IdentityIteratorType_spec, NULL);
    if (state->dict_iter_type == NULL) {
        return -1;
    }
    PyType_Spec *specs[] = {&IdentityKeysType_spec, &IdentityItemsType_spec, &IdentityValuesType_spec};
    for (int i = 0; i < 3; i++) {
        state->view_types[i] = (PyTypeObject *)PyType_FromModuleAndSpec(module, specs[i], NULL);
        if (state->view_types[i] == NULL || PyModule_AddType(module, state->view_types[i]) < 0) {
            return -1;
        }
    }
    return 0;
}
