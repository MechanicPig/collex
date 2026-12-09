/* Adapted from CPython 3.15.2, Objects/odictobject.c.
 * Copyright and license notices are in LICENSE.cpython.
 */
#include <Python.h>
#include <assert.h>
#include <stddef.h>

#include "ordered.h"
#include "iteritems.h"

static struct PyModuleDef ordered_module;
static char odict_token;
static char odict_setview_token;

typedef struct {
    PyTypeObject *iterator_type;
    PyTypeObject *keys_type;
    PyTypeObject *items_type;
    PyTypeObject *values_type;
} ordered_state;

static ordered_state *
ordered_get_state(PyObject *op)
{
    PyObject *module = PyType_GetModuleByDef(Py_TYPE(op), &ordered_module);
    assert(module != NULL);
    return PyModule_GetState(module);
}

static int odict_setitem(PyObject *, PyObject *, PyObject *);
static int odict_delitem(PyObject *, PyObject *);
static int odict_setitem_hash(PyObject *, PyObject *, PyObject *, Py_hash_t);

/* Write only the backing dict with the supplied hash. Callers maintain the node index. */
static int
odict_dict_setitem_known_hash(PyObject *mapping, PyObject *key, PyObject *value, Py_hash_t hash)
{
    return _PyDict_SetItem_KnownHash_LockHeld((PyDictObject *)mapping, key, value, hash);
}

static PyObject *
odict_dict_value_ref(PyObject *mapping, PyObject *key, Py_hash_t hash)
{
    PyObject *value;
    _PyDict_GetItemRef_KnownHash_LockHeld((PyDictObject *)mapping, key, hash, &value);
    return value;
}

#define OrderedDict_Check(op) (PyType_GetBaseByToken(Py_TYPE(op), &odict_token, NULL) > 0)
#define OrderedDict_CheckExact(op) (PyType_GetSlot(Py_TYPE(op), Py_tp_token) == &odict_token)

typedef struct odict_node OrderedDictNode;

/* OrderedDictObject */
typedef struct {
    PyDictObject od_dict;        /* the underlying dict */
    OrderedDictNode *od_first;        /* first node in the linked list, if any */
    OrderedDictNode *od_last;         /* last node in the linked list, if any */
    OrderedDictNode **od_nodes;  /* mirrors the backing dict's entries */
    Py_ssize_t od_nodes_size;
    PyDictKeysObject *od_resize_sentinel;
    size_t od_state;            /* order version and low-bit mutation guard */
    PyObject *od_inst_dict;      /* OrderedDict().__dict__ */
    PyObject *od_weakreflist;    /* holds weakrefs to the odict */
} OrderedDictObject;

static int odict_insert_hash(OrderedDictObject *, PyObject *, PyObject *,
                             Py_hash_t, OrderedDictNode *);

#define ODICT_CAST(op) ((OrderedDictObject *)(op))
#define ODICT_STATE_RESERVED_BITS 1
#define ODICT_BUSY ((size_t)1)
#define ODICT_STATE_INC(od) ((od)->od_state += (size_t)1 << ODICT_STATE_RESERVED_BITS)

static inline size_t
odict_version(const OrderedDictObject *od)
{
    return od->od_state >> ODICT_STATE_RESERVED_BITS;
}

static inline void
odict_end_mutation(OrderedDictObject *od)
{
    od->od_state &= ~ODICT_BUSY;
}

/* ----------------------------------------------
 * odict keys (a simple doubly-linked list)
 */

struct odict_node {
    PyObject *key;
    Py_hash_t hash;
    OrderedDictNode *next;
    OrderedDictNode *prev;
};

#define ODICT_NODE_KEY(node) \
    (node->key)
#define ODICT_NODE_HASH(node) \
    (node->hash)
#define ODICT_NODE_PREV(node) (node->prev)
#define ODICT_NODE_NEXT(node) (node->next)

#define ODICT_FIRST(od) (ODICT_CAST(od)->od_first)
#define ODICT_LAST(od) (ODICT_CAST(od)->od_last)
#define ODICT_EMPTY(od) (ODICT_FIRST(od) == NULL)
#define ODICT_FOREACH(od, node) \
    for (node = ODICT_FIRST(od); node != NULL; node = ODICT_NODE_NEXT(node))

/* Replace the node array with one indexed by the current dict's entries.
   Like CPython, defer this work until an operation needs the index. Use
   canonical key identity so rebuilding cannot call back into Python. */
static int
odict_resize(OrderedDictObject *self)
{
    PyDictKeysObject *keys = self->od_dict.ma_keys;
    Py_ssize_t size = DK_SIZE(keys);
    OrderedDictNode **nodes = PyMem_Calloc((size_t)size, sizeof(*nodes));
    if (nodes == NULL) {
        PyErr_NoMemory();
        return -1;
    }
    OrderedDictNode *node;
    ODICT_FOREACH(self, node) {
        Py_ssize_t index = odict_dict_find_entry(keys, node->key, node->hash);
        if (index < 0) {
            PyMem_Free(nodes);
            PyErr_SetString(PyExc_RuntimeError, "OrderedDict keys and order are out of sync");
            return -1;
        }
        nodes[index] = node;
    }

    PyMem_Free(self->od_nodes);
    self->od_nodes = nodes;
    self->od_nodes_size = size;
    self->od_resize_sentinel = keys;
    return 0;
}

static int
odict_index_is_current(OrderedDictObject *self)
{
    PyDictKeysObject *keys = self->od_dict.ma_keys;
    return self->od_resize_sentinel == keys && self->od_nodes_size == DK_SIZE(keys);
}

static OrderedDictNode *
odict_find_node_hash(OrderedDictObject *self, PyObject *key, Py_hash_t hash,
                     Py_ssize_t *index_out)
{
    if (ODICT_EMPTY(self)) {
        return NULL;
    }
    if (!odict_index_is_current(self) && odict_resize(self) < 0) {
        return NULL;
    }

    size_t version = odict_version(self);
    PyObject *value;
    Py_ssize_t index = _Py_dict_lookup(&self->od_dict, key, hash, &value);
    if (index == DKIX_ERROR) {
        return NULL;
    }
    if (version != odict_version(self)) {
        PyErr_SetString(PyExc_RuntimeError, "OrderedDict mutated during lookup");
        return NULL;
    }
    if (index < 0) {
        return NULL;
    }
    /* A callback may have changed the representation without changing order. */
    if (!odict_index_is_current(self) && odict_resize(self) < 0) {
        return NULL;
    }
    if (index_out != NULL) {
        *index_out = index;
    }
    return self->od_nodes[index];
}

static OrderedDictNode *
odict_find_node(OrderedDictObject *od, PyObject *key, Py_ssize_t *index_out)
{
    Py_hash_t hash = PyObject_Hash(key);
    return hash == -1 ? NULL : odict_find_node_hash(od, key, hash, index_out);
}

static void
odict_key_error(PyObject *key)
{
    PyObject *args = PyTuple_Pack(1, key);
    if (args != NULL) {
        PyErr_SetObject(PyExc_KeyError, args);
        Py_DECREF(args);
    }
}

static int
odict_begin_mutation(OrderedDictObject *od)
{
    if (od->od_state & ODICT_BUSY) {
        PyErr_SetString(PyExc_RuntimeError, "reentrant mutation of OrderedDict");
        return -1;
    }
    od->od_state |= ODICT_BUSY;
    return 0;
}

static void
odict_add_head(OrderedDictObject *od, OrderedDictNode *node)
{
    ODICT_NODE_PREV(node) = NULL;
    ODICT_NODE_NEXT(node) = ODICT_FIRST(od);
    if (ODICT_FIRST(od) == NULL)
        ODICT_LAST(od) = node;
    else
        ODICT_NODE_PREV(ODICT_FIRST(od)) = node;
    ODICT_FIRST(od) = node;
    ODICT_STATE_INC(od);
}

static void
odict_add_tail(OrderedDictObject *od, OrderedDictNode *node)
{
    ODICT_NODE_PREV(node) = ODICT_LAST(od);
    ODICT_NODE_NEXT(node) = NULL;
    if (ODICT_LAST(od) == NULL)
        ODICT_FIRST(od) = node;
    else
        ODICT_NODE_NEXT(ODICT_LAST(od)) = node;
    ODICT_LAST(od) = node;
    ODICT_STATE_INC(od);
}

static void
odictnode_dealloc(OrderedDictNode *node)
{
    Py_DECREF(node->key);
    PyMem_Free(node);
}

/* Unlink the node without touching the index. Always invalidate iterators. */
static void
odict_unlink_node(OrderedDictObject *od, OrderedDictNode *node)
{
    if (ODICT_FIRST(od) == node)
        ODICT_FIRST(od) = ODICT_NODE_NEXT(node);
    else if (ODICT_NODE_PREV(node) != NULL)
        ODICT_NODE_NEXT(ODICT_NODE_PREV(node)) = ODICT_NODE_NEXT(node);

    if (ODICT_LAST(od) == node)
        ODICT_LAST(od) = ODICT_NODE_PREV(node);
    else if (ODICT_NODE_NEXT(node) != NULL)
        ODICT_NODE_PREV(ODICT_NODE_NEXT(node)) = ODICT_NODE_PREV(node);

    ODICT_NODE_PREV(node) = NULL;
    ODICT_NODE_NEXT(node) = NULL;
    ODICT_STATE_INC(od);
}

/* Remove the index entry, unlink the node, and release it. */
static void
odict_delete_node(OrderedDictObject *od, OrderedDictNode *node, Py_ssize_t index)
{
    if (odict_index_is_current(od)) {
        assert(od->od_nodes[index] == node);
        od->od_nodes[index] = NULL;
    }
    odict_unlink_node(od, node);
    odictnode_dealloc(node);
}

static void
odict_clear_nodes(OrderedDictObject *od)
{
    PyMem_Free(od->od_nodes);
    od->od_nodes = NULL;
    od->od_nodes_size = 0;
    od->od_resize_sentinel = NULL;

    OrderedDictNode *node = ODICT_FIRST(od);
    ODICT_FIRST(od) = ODICT_LAST(od) = NULL;
    ODICT_STATE_INC(od);
    while (node != NULL) {
        OrderedDictNode *next = node->next;
        odictnode_dealloc(node);
        node = next;
    }
}

static int
odict_keys_equal_lock_held(OrderedDictObject *a, OrderedDictObject *b)
{
    OrderedDictNode *node_a, *node_b;

    // Save the operands' versions to detect mutations.
    const size_t version_a = odict_version(a);
    const size_t version_b = odict_version(b);

    node_a = ODICT_FIRST(a);
    node_b = ODICT_FIRST(b);
    while (1) {
        if (node_a == NULL && node_b == NULL) {
            /* success: hit the end of each at the same time */
            return 1;
        }
        else if (node_a == NULL || node_b == NULL) {
            /* unequal length */
            return 0;
        }
        else {
            PyObject *key_a = Py_NewRef(ODICT_NODE_KEY(node_a));
            PyObject *key_b = Py_NewRef(ODICT_NODE_KEY(node_b));
            int res = PyObject_RichCompareBool(key_a, key_b, Py_EQ);
            Py_DECREF(key_a);
            Py_DECREF(key_b);
            if (res < 0) {
                return res;
            }
            else if (odict_version(a) != version_a || odict_version(b) != version_b) {
                PyErr_SetString(PyExc_RuntimeError,
                                "OrderedDict mutated during iteration");
                return -1;
            }
            else if (res == 0) {
                // This check comes after the version check
                // in order for the exception to be set correctly.
                return 0;
            }

            /* otherwise it must match, so move on to the next one */
            node_a = ODICT_NODE_NEXT(node_a);
            node_b = ODICT_NODE_NEXT(node_b);
        }
    }
}

static int
odict_keys_equal(OrderedDictObject *a, OrderedDictObject *b)
{
    int result;
    Py_BEGIN_CRITICAL_SECTION2((PyObject *)a, (PyObject *)b);
    result = odict_keys_equal_lock_held(a, b);
    Py_END_CRITICAL_SECTION2();
    return result;
}

/* ----------------------------------------------
 * OrderedDict mapping methods
 */

/* mp_ass_subscript: __setitem__() and __delitem__() */

static int
odict_mp_ass_sub(PyObject *self, PyObject *key, PyObject *value)
{
    if (value == NULL)
        return odict_delitem(self, key);
    else
        return odict_setitem(self, key, value);
}

/* tp_as_mapping */

/* ----------------------------------------------
 * OrderedDict number methods
 */

static int odict_merge(PyObject *, PyObject *);
static int odict_merge_pairs(PyObject *, PyObject *);

static PyObject *
odict_or(PyObject *left, PyObject *right)
{
    PyTypeObject *type;
    PyObject *other;
    if (OrderedDict_Check(left)) {
        type = Py_TYPE(left);
        other = right;
    }
    else {
        type = Py_TYPE(right);
        other = left;
    }
    if (!PyAnyDict_Check(other)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    PyObject *new = PyObject_CallOneArg((PyObject*)type, left);
    if (!new) {
        return NULL;
    }
    if (odict_merge(new, right) < 0) {
        Py_DECREF(new);
        return NULL;
    }
    return new;
}

static PyObject *
odict_ior(PyObject *self, PyObject *other)
{
    if (odict_merge(self, other) < 0) {
        return NULL;
    }
    return Py_NewRef(self);
}

/* tp_as_number */

/* ----------------------------------------------
 * OrderedDict methods
 */

/* fromkeys() */

static PyObject *
OrderedDict_fromkeys_impl(PyTypeObject *type, PyObject *iterable, PyObject *value)

{
    PyObject *result = PyObject_CallNoArgs((PyObject *)type);
    if (result == NULL) {
        return NULL;
    }
    PyObject *it = PyObject_GetIter(iterable);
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
odict_sizeof_lock_held(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    PyObject *method = PyObject_GetAttrString((PyObject *)&PyDict_Type, "__sizeof__");
    if (method == NULL) {
        return NULL;
    }
    PyObject *size = PyObject_CallOneArg(method, op);
    Py_DECREF(method);
    if (size == NULL) {
        return NULL;
    }
    OrderedDictObject *od = ODICT_CAST(op);
    PyObject *extra = PyLong_FromSize_t((size_t)od->od_nodes_size * sizeof(OrderedDictNode *) +
                                      (size_t)od->od_dict.ma_used * sizeof(OrderedDictNode));
    PyObject *result = extra == NULL ? NULL : PyNumber_Add(size, extra);
    Py_XDECREF(extra);
    Py_DECREF(size);
    return result;
}

static PyObject *
odict_sizeof(PyObject *op, PyObject *ignored)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_sizeof_lock_held(op, ignored);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_reduce(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    PyObject *state = PyObject_CallMethod(op, "__getstate__", NULL);
    if (state == NULL) {
        return NULL;
    }
    PyObject *args = PyTuple_New(0);
    PyObject *items = args == NULL ? NULL : PyObject_CallMethod(op, "items", NULL);
    PyObject *it = items == NULL ? NULL : PyObject_GetIter(items);
    PyObject *result = it == NULL ? NULL :
        PyTuple_Pack(5, Py_TYPE(op), args, state, Py_None, it);
    Py_XDECREF(it);
    Py_XDECREF(items);
    Py_XDECREF(args);
    Py_DECREF(state);
    return result;
}

/* setdefault(): Skips __missing__() calls. */

static PyObject *
OrderedDict_setdefault_impl_lock_held(OrderedDictObject *self, PyObject *key,
                            PyObject *default_value)
{
    PyObject *mapping = (PyObject *)self;
    if (!OrderedDict_CheckExact(self)) {
        int exists = PySequence_Contains(mapping, key);
        if (exists < 0) {
            return NULL;
        }
        if (exists) {
            return PyObject_GetItem(mapping, key);
        }
        return PyObject_SetItem(mapping, key, default_value) < 0 ?
               NULL : Py_NewRef(default_value);
    }

    if (odict_begin_mutation(self) < 0) {
        return NULL;
    }
    PyObject *result = NULL;
    Py_hash_t hash = PyObject_Hash(key);
    if (hash != -1) {
        result = odict_dict_value_ref(mapping, key, hash);
        if (result == NULL && !PyErr_Occurred() &&
            odict_setitem_hash(mapping, key, default_value, hash) == 0) {
            result = Py_NewRef(default_value);
        }
    }
    odict_end_mutation(self);
    return result;
}

static PyObject *
OrderedDict_setdefault_impl(OrderedDictObject *self, PyObject *key,
                            PyObject *default_value)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    result = OrderedDict_setdefault_impl_lock_held(self, key, default_value);
    Py_END_CRITICAL_SECTION();
    return result;
}

/*
 * The caller holds the mutation guard. Pop with the query key, preserving the
 * backing dict's lookup semantics. A successful pop consumes the live node
 * and transfers a strong value reference to the caller.
 */
static int
odict_pop_query(OrderedDictObject *self, OrderedDictNode *node, Py_ssize_t index,
                PyObject *key, PyObject **value)
{
    assert(node != NULL);
#ifdef Py_GIL_DISABLED
    /* Retain both objects until the backing table and ordering list agree. */
    PyObject *stored_key = Py_NewRef(node->key);
    PyDictKeysObject *keys = self->od_dict.ma_keys;
    size_t slot;
    index = odict_dict_find_entry_at(keys, stored_key, node->hash, &slot);
    assert(index >= 0);
    *value = Py_NewRef(DK_IS_UNICODE(keys) ? DK_UNICODE_ENTRIES(keys)[index].me_value :
                                           DK_ENTRIES(keys)[index].me_value);
    odict_dict_remove_slot(&self->od_dict, slot, index);
    odict_delete_node(self, node, index);
    _PyDict_NotifyEvent(PyDict_EVENT_DELETED, &self->od_dict, key, NULL);
    Py_DECREF(stored_key);
    return 1;
#else
    int status = PyDict_Pop((PyObject *)self, key, value);
    if (status == 1) {
        odict_delete_node(self, node, index);
    }
    return status;
#endif
}

/* pop() skips __missing__() calls. */
static PyObject *
OrderedDict_pop_impl_lock_held(OrderedDictObject *self, PyObject *key,
                     PyObject *default_value)
{
    if (odict_begin_mutation(self) < 0) {
        return NULL;
    }
    Py_ssize_t index;
    OrderedDictNode *node = odict_find_node(self, key, &index);
    PyObject *value = NULL;
    if (node != NULL) {
        if (odict_pop_query(self, node, index, key, &value) == 0) {
            odict_key_error(key);
        }
    }
    else if (!PyErr_Occurred()) {
        if (default_value != NULL) {
            value = Py_NewRef(default_value);
        }
        else {
            odict_key_error(key);
        }
    }
    odict_end_mutation(self);
    return value;
}

static PyObject *
OrderedDict_pop_impl(OrderedDictObject *self, PyObject *key,
                     PyObject *default_value)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    result = OrderedDict_pop_impl_lock_held(self, key, default_value);
    Py_END_CRITICAL_SECTION();
    return result;
}

/*
 * The caller holds the mutation guard and a reference to node->key. Hold the
 * value across backing dict deletion so its finalizer sees the updated order.
 * Success consumes the live node and returns the strong reference to its value.
 */
static PyObject *
odict_pop_node_known_hash(OrderedDictObject *self, OrderedDictNode *node)
{
    PyObject *mapping = (PyObject *)self;
    PyObject *key = ODICT_NODE_KEY(node);
    Py_hash_t hash = ODICT_NODE_HASH(node);
    PyObject *value = odict_dict_value_ref(mapping, key, hash);
    if (value == NULL) {
        if (!PyErr_Occurred()) {
            odict_key_error(key);
        }
        return NULL;
    }
    Py_ssize_t index = odict_dict_find_entry(self->od_dict.ma_keys, key, hash);
    assert(index >= 0);
    if (_PyDict_DelItem_KnownHash_LockHeld(mapping, key, hash) < 0) {
        Py_DECREF(value);
        return NULL;
    }
    odict_delete_node(self, node, index);
    return value;
}

static PyObject *
OrderedDict_popitem_impl_lock_held(OrderedDictObject *self, int last)
{
    /* Allocate before selecting a node, since allocation can run GC. */
    PyObject *result = PyTuple_New(2);
    if (result == NULL) {
        return NULL;
    }
    if (odict_begin_mutation(self) < 0) {
        Py_DECREF(result);
        return NULL;
    }
    if (ODICT_EMPTY(self)) {
        odict_end_mutation(self);
        Py_DECREF(result);
        PyErr_SetString(PyExc_KeyError, "dictionary is empty");
        return NULL;
    }

    OrderedDictNode *node = last ? ODICT_LAST(self) : ODICT_FIRST(self);
    PyObject *key = Py_NewRef(ODICT_NODE_KEY(node));
    PyObject *value = odict_pop_node_known_hash(self, node);
    odict_end_mutation(self);
    if (value == NULL) {
        Py_DECREF(key);
        Py_DECREF(result);
        return NULL;
    }
    PyTuple_SET_ITEM(result, 0, key);
    PyTuple_SET_ITEM(result, 1, value);
    return result;
}

static PyObject *
OrderedDict_popitem_impl(OrderedDictObject *self, int last)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    result = OrderedDict_popitem_impl_lock_held(self, last);
    Py_END_CRITICAL_SECTION();
    return result;
}

/* keys() */

/* MutableMapping.keys() does not have a docstring. */
PyDoc_STRVAR(odict_keys__doc__, "");

static PyObject * odictkeys_new(PyObject *od, PyObject *Py_UNUSED(ignored));  /* forward */

/* values() */

/* MutableMapping.values() does not have a docstring. */
PyDoc_STRVAR(odict_values__doc__, "");

static PyObject * odictvalues_new(PyObject *od, PyObject *Py_UNUSED(ignored));  /* forward */

/* items() */

/* MutableMapping.items() does not have a docstring. */
PyDoc_STRVAR(odict_items__doc__, "");

static PyObject * odictitems_new(PyObject *od, PyObject *Py_UNUSED(ignored));  /* forward */

/* update() */

/* MutableMapping.update() does not have a docstring. */
PyDoc_STRVAR(odict_update__doc__, "");

/* forward */
static PyObject * odict_update(PyObject *, PyObject *const *, Py_ssize_t, PyObject *);


static PyObject *
OrderedDict_clear_impl_lock_held(OrderedDictObject *self)
{
    if (odict_begin_mutation(self) < 0) {
        return NULL;
    }
    odict_clear_nodes(self);
    PyDict_Clear((PyObject *)self);
    odict_end_mutation(self);
    Py_RETURN_NONE;
}

static PyObject *
OrderedDict_clear_impl(OrderedDictObject *self)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    result = OrderedDict_clear_impl_lock_held(self);
    Py_END_CRITICAL_SECTION();
    return result;
}

/* copy() */

static PyObject *
OrderedDict_copy_impl_lock_held(PyObject *od)
{
    OrderedDictNode *node;
    PyObject *od_copy;

    od_copy = PyObject_CallNoArgs((PyObject *)Py_TYPE(od));
    if (od_copy == NULL) {
        return NULL;
    }
    size_t version = odict_version(ODICT_CAST(od));
    ODICT_FOREACH(od, node) {
        PyObject *key = Py_NewRef(node->key);
        PyObject *value = PyObject_GetItem(od, key);
        int status = value == NULL ? -1 : PyObject_SetItem(od_copy, key, value);
        Py_XDECREF(value);
        Py_DECREF(key);
        if (status < 0) {
            Py_DECREF(od_copy);
            return NULL;
        }
        if (odict_version(ODICT_CAST(od)) != version) {
            Py_DECREF(od_copy);
            PyErr_SetString(PyExc_RuntimeError, "OrderedDict mutated during iteration");
            return NULL;
        }
    }
    return od_copy;
}

static PyObject *
OrderedDict_copy_impl(PyObject *od)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)od);
    result = OrderedDict_copy_impl_lock_held(od);
    Py_END_CRITICAL_SECTION();
    return result;
}

/* __reversed__() */

PyDoc_STRVAR(odict_reversed__doc__, "od.__reversed__() <==> reversed(od)");

#define ODICT_ITER_REVERSED 1
#define ODICT_ITER_KEYS 2
#define ODICT_ITER_VALUES 4
#define ODICT_ITER_ITEMS (ODICT_ITER_KEYS|ODICT_ITER_VALUES)

/* forward */
static PyObject * odictiter_new(OrderedDictObject *, int);

static PyObject *
odict_reversed(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    OrderedDictObject *od = ODICT_CAST(op);
    return odictiter_new(od, ODICT_ITER_KEYS|ODICT_ITER_REVERSED);
}

/* move_to_end() */

static PyObject *
OrderedDict_move_to_end_impl_lock_held(OrderedDictObject *self, PyObject *key, int last)
{
    OrderedDictNode *node;

    if (ODICT_EMPTY(self)) {
        odict_key_error(key);
        return NULL;
    }
    node = last ? ODICT_LAST(self) : ODICT_FIRST(self);
    if (key != ODICT_NODE_KEY(node)) {
        node = odict_find_node(self, key, NULL);
        if (node == NULL) {
            if (!PyErr_Occurred())
                odict_key_error(key);
            return NULL;
        }
        if (last) {
            /* Only move if not already the last one. */
            if (node != ODICT_LAST(self)) {
                odict_unlink_node(self, node);
                odict_add_tail(self, node);
            }
        }
        else {
            /* Only move if not already the first one. */
            if (node != ODICT_FIRST(self)) {
                odict_unlink_node(self, node);
                odict_add_head(self, node);
            }
        }
    }
    Py_RETURN_NONE;
}

static PyObject *
OrderedDict_move_to_end_impl(OrderedDictObject *self, PyObject *key, int last)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)self);
    result = OrderedDict_move_to_end_impl_lock_held(self, key, last);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_fromkeys(PyObject *type, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    PyObject *iterable, *value = Py_None;
    static const char *const keywords[] = {"iterable", "value", NULL};
    if (!PyArg_ParseArrayAndKeywords(args, nargs, kwnames, "O|O:fromkeys", keywords,
                                    &iterable, &value)) {
        return NULL;
    }
    return OrderedDict_fromkeys_impl((PyTypeObject *)type, iterable, value);
}

static PyObject *
odict_setdefault(PyObject *op, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    PyObject *key, *value = Py_None;
    static const char *const keywords[] = {"key", "default", NULL};
    if (!PyArg_ParseArrayAndKeywords(args, nargs, kwnames, "O|O:setdefault", keywords,
                                    &key, &value)) {
        return NULL;
    }
    return OrderedDict_setdefault_impl(ODICT_CAST(op), key, value);
}

static PyObject *
odict_pop(PyObject *op, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    PyObject *key, *value = NULL;
    static const char *const keywords[] = {"key", "default", NULL};
    if (!PyArg_ParseArrayAndKeywords(args, nargs, kwnames, "O|O:pop", keywords, &key, &value)) {
        return NULL;
    }
    return OrderedDict_pop_impl(ODICT_CAST(op), key, value);
}

static PyObject *
odict_popitem(PyObject *op, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    int last = 1;
    static const char *const keywords[] = {"last", NULL};
    if (!PyArg_ParseArrayAndKeywords(args, nargs, kwnames, "|p:popitem", keywords, &last)) {
        return NULL;
    }
    return OrderedDict_popitem_impl(ODICT_CAST(op), last);
}

static PyObject *
odict_move_to_end(PyObject *op, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    PyObject *key;
    PyObject *last_arg = NULL;
    int last = 1;
    if (kwnames == NULL && (nargs == 1 || nargs == 2)) {
        key = args[0];
        if (nargs == 2) {
            last_arg = args[1];
        }
    }
    else if (nargs == 1 && kwnames != NULL && PyTuple_GET_SIZE(kwnames) == 1 &&
             PyUnicode_EqualToUTF8AndSize(PyTuple_GET_ITEM(kwnames, 0), "last", 4)) {
        key = args[0];
        last_arg = args[1];
    }
    else {
        static const char *const keywords[] = {"key", "last", NULL};
        if (!PyArg_ParseArrayAndKeywords(args, nargs, kwnames, "O|p:move_to_end",
                                        keywords, &key, &last)) {
            return NULL;
        }
    }
    if (last_arg != NULL && (last = PyObject_IsTrue(last_arg)) < 0) {
        return NULL;
    }
    OrderedDictObject *self = ODICT_CAST(op);
    if (odict_begin_mutation(self) < 0) {
        return NULL;
    }
    PyObject *result = OrderedDict_move_to_end_impl(self, key, last);
    odict_end_mutation(self);
    return result;
}

static void
odict_insert_node_before(OrderedDictObject *od, OrderedDictNode *node, OrderedDictNode *next)
{
    if (next == NULL) {
        odict_add_tail(od, node);
    }
    else if (next == od->od_first) {
        odict_add_head(od, node);
    }
    else {
        node->prev = next->prev;
        node->next = next;
        next->prev->next = node;
        next->prev = node;
        ODICT_STATE_INC(od);
    }
}

static OrderedDictNode *
odict_require_node(OrderedDictObject *self, PyObject *key)
{
    OrderedDictNode *node = odict_find_node(self, key, NULL);
    if (node == NULL && !PyErr_Occurred()) {
        odict_key_error(key);
    }
    return node;
}

static void
odict_relink_relative(OrderedDictObject *self, OrderedDictNode *node,
                      OrderedDictNode *position, int after)
{
    OrderedDictNode *next = after ? position->next : position;
    if (node != next && node->next != next) {
        odict_unlink_node(self, node);
        odict_insert_node_before(self, node, next);
    }
}

/* The caller holds the mutation guard across all lookups and insertion. */
static int
odict_insert_relative_impl(OrderedDictObject *self, PyObject *anchor, PyObject *key,
                           PyObject *value, int after)
{
    OrderedDictNode *position = odict_require_node(self, anchor);
    if (position == NULL) {
        return -1;
    }
    Py_hash_t hash = PyObject_Hash(key);
    if (hash == -1) {
        return -1;
    }
    if (odict_find_node_hash(self, key, hash, NULL) != NULL) {
        odict_key_error(key);
        return -1;
    }
    if (PyErr_Occurred()) {
        return -1;
    }
    OrderedDictNode *next = after ? position->next : position;
    return odict_insert_hash(self, key, value, hash, next);
}

static PyObject *
odict_insert_relative_lock_held(PyObject *op, PyObject *const *args, Py_ssize_t nargs,
                      const char *name, int after)
{
    if (nargs != 3) {
        PyErr_Format(PyExc_TypeError, "%s expected 3 arguments, got %zd", name, nargs);
        return NULL;
    }
    OrderedDictObject *self = ODICT_CAST(op);
    if (odict_begin_mutation(self) < 0) {
        return NULL;
    }
    int result = odict_insert_relative_impl(self, args[0], args[1], args[2], after);
    odict_end_mutation(self);
    if (result < 0) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
odict_insert_relative(PyObject *op, PyObject *const *args, Py_ssize_t nargs,
                      const char *name, int after)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_insert_relative_lock_held(op, args, nargs, name, after);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_move_relative_lock_held(PyObject *op, PyObject *const *args, Py_ssize_t nargs,
                    const char *name, int after)
{
    if (nargs != 2) {
        PyErr_Format(PyExc_TypeError, "%s expected 2 arguments, got %zd", name, nargs);
        return NULL;
    }
    OrderedDictObject *self = ODICT_CAST(op);
    if (odict_begin_mutation(self) < 0) {
        return NULL;
    }
    PyObject *key = args[0];
    PyObject *anchor = args[1];
    OrderedDictNode *position = odict_require_node(self, anchor);
    OrderedDictNode *node = position == NULL ? NULL : odict_require_node(self, key);
    if (node != NULL) {
        odict_relink_relative(self, node, position, after);
    }
    odict_end_mutation(self);
    if (node == NULL) {
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyObject *
odict_move_relative(PyObject *op, PyObject *const *args, Py_ssize_t nargs,
                    const char *name, int after)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_move_relative_lock_held(op, args, nargs, name, after);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_insert_before(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    return odict_insert_relative(op, args, nargs, "insert_before", 0);
}

static PyObject *
odict_insert_after(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    return odict_insert_relative(op, args, nargs, "insert_after", 1);
}

static PyObject *
odict_move_before(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    return odict_move_relative(op, args, nargs, "move_before", 0);
}

static PyObject *
odict_move_after(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    return odict_move_relative(op, args, nargs, "move_after", 1);
}

static PyObject *
odict_neighbor_key_lock_held(PyObject *op, PyObject *key, PyObject *default_value, int previous)
{
    OrderedDictNode *node = odict_find_node(ODICT_CAST(op), key, NULL);
    if (node != NULL) {
        node = previous ? node->prev : node->next;
    }
    if (node == NULL) {
        if (!PyErr_Occurred()) {
            if (default_value != NULL) {
                return Py_NewRef(default_value);
            }
            odict_key_error(key);
        }
        return NULL;
    }
    return Py_NewRef(node->key);
}

static PyObject *
odict_neighbor_key(PyObject *op, PyObject *key, PyObject *default_value, int previous)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_neighbor_key_lock_held(op, key, default_value, previous);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_peek_before(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *key, *default_value = NULL;
    if (!PyArg_ParseArray(args, nargs, "O|O:peek_before", &key, &default_value)) {
        return NULL;
    }
    return odict_neighbor_key(op, key, default_value, 1);
}

static PyObject *
odict_peek_after(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *key, *default_value = NULL;
    if (!PyArg_ParseArray(args, nargs, "O|O:peek_after", &key, &default_value)) {
        return NULL;
    }
    return odict_neighbor_key(op, key, default_value, 0);
}

static PyObject *
odict_rename_key_lock_held(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *old_key, *new_key;
    OrderedDictObject *self = ODICT_CAST(op);
    if (!PyArg_ParseArray(args, nargs, "OO:rename_key", &old_key, &new_key) ||
        odict_begin_mutation(self) < 0) {
        return NULL;
    }

    PyObject *value = NULL;
    PyObject *removed_key = NULL;
    PyObject *result = NULL;
    OrderedDictNode *node = odict_require_node(self, old_key);
    if (node == NULL) {
        goto done;
    }
    Py_hash_t hash = PyObject_Hash(new_key);
    if (hash == -1) {
        goto done;
    }
    OrderedDictNode *existing = odict_find_node_hash(self, new_key, hash, NULL);
    if (existing != NULL) {
        if (existing == node) {
            result = Py_None;
        }
        else {
            odict_key_error(new_key);
        }
        goto done;
    }
    if (PyErr_Occurred()) {
        goto done;
    }
    value = odict_dict_value_ref(op, node->key, node->hash);
    if (value == NULL) {
        if (!PyErr_Occurred()) {
            odict_key_error(old_key);
        }
        goto done;
    }

    /* A second lookup can change its answer if equality is stateful. Never
       overwrite an existing value, even if preflight found no conflict. */
    int status = PyDict_SetDefaultRef(op, new_key, value, NULL);
    if (status != 0) {
        if (status > 0) {
            odict_key_error(new_key);
        }
        goto done;
    }

    /* Insertion can resize. From here until both structures agree, use only
       canonical identity and cached hashes, with no callbacks or allocation. */
    PyDictKeysObject *keys = self->od_dict.ma_keys;
    size_t slot = 0;
    Py_ssize_t old_index = odict_dict_find_entry_at(keys, node->key, node->hash, &slot);
    assert(old_index >= 0);
    Py_ssize_t new_index = keys->dk_nentries - 1;
    hash = DK_IS_UNICODE(keys) ? PyUnstable_Unicode_GET_CACHED_HASH(new_key) :
                               DK_ENTRIES(keys)[new_index].me_hash;
    removed_key = node->key;
    odict_dict_remove_slot(&self->od_dict, slot, old_index);
    node->key = Py_NewRef(new_key);
    node->hash = hash;
    if (odict_index_is_current(self)) {
        self->od_nodes[old_index] = NULL;
        self->od_nodes[new_index] = node;
    }
    ODICT_STATE_INC(self);
    _PyDict_NotifyEvent(PyDict_EVENT_DELETED, &self->od_dict, removed_key, NULL);
    result = Py_None;

done:
    odict_end_mutation(self);
    Py_XDECREF(value);
    Py_XDECREF(removed_key);
    return Py_XNewRef(result);
}

static PyObject *
odict_rename_key(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_rename_key_lock_held(op, args, nargs);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_swap_lock_held(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *first, *second;
    OrderedDictObject *od = ODICT_CAST(op);
    if (!PyArg_ParseArray(args, nargs, "OO:swap", &first, &second) || odict_begin_mutation(od) < 0) {
        return NULL;
    }
    OrderedDictNode *a = odict_find_node(od, first, NULL);
    OrderedDictNode *b = a == NULL ? NULL : odict_find_node(od, second, NULL);
    if (b == NULL) {
        odict_end_mutation(od);
        if (!PyErr_Occurred()) {
            odict_key_error(a == NULL ? first : second);
        }
        return NULL;
    }
    if (a != b) {
        if (b->next == a) {
            OrderedDictNode *swap = a;
            a = b;
            b = swap;
        }
        OrderedDictNode *after_a = a->next;
        OrderedDictNode *after_b = b->next;
        odict_unlink_node(od, a);
        if (after_a == b) {
            odict_insert_node_before(od, a, after_b);
        }
        else {
            odict_unlink_node(od, b);
            odict_insert_node_before(od, b, after_a);
            odict_insert_node_before(od, a, after_b);
        }
    }
    odict_end_mutation(od);
    Py_RETURN_NONE;
}

static PyObject *
odict_swap(PyObject *op, PyObject *const *args, Py_ssize_t nargs)
{
    PyObject *result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_swap_lock_held(op, args, nargs);
    Py_END_CRITICAL_SECTION();
    return result;
}

static PyObject *
odict_clear(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    return OrderedDict_clear_impl(ODICT_CAST(op));
}

static PyObject *
odict_copy(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    return OrderedDict_copy_impl(op);
}

static PyMethodDef odict_methods[] = {
    {"fromkeys", (PyCFunction)(void(*)(void))odict_fromkeys,
     METH_FASTCALL | METH_KEYWORDS | METH_CLASS, "Create an ordered dictionary from keys."},
    {"__sizeof__", odict_sizeof, METH_NOARGS, "Size of the dictionary in memory, in bytes."},
    {"__reduce__", odict_reduce, METH_NOARGS, "Return state information for pickling."},
    {"setdefault", (PyCFunction)(void(*)(void))odict_setdefault,
     METH_FASTCALL | METH_KEYWORDS, "Return the value, inserting the default when missing."},
    {"pop", (PyCFunction)(void(*)(void))odict_pop,
     METH_FASTCALL | METH_KEYWORDS, "Remove a key and return its value."},
    {"popitem", (PyCFunction)(void(*)(void))odict_popitem,
     METH_FASTCALL | METH_KEYWORDS, "Remove and return the first or last item."},
    {"keys", odictkeys_new, METH_NOARGS, odict_keys__doc__},
    {"values", odictvalues_new, METH_NOARGS, odict_values__doc__},
    {"items", odictitems_new, METH_NOARGS, odict_items__doc__},
    {"update", (PyCFunction)(void(*)(void))odict_update,
     METH_FASTCALL | METH_KEYWORDS, odict_update__doc__},
    {"clear", odict_clear, METH_NOARGS, "Remove all items."},
    {"copy", odict_copy, METH_NOARGS, "Return a shallow copy."},
    {"__reversed__", odict_reversed, METH_NOARGS, odict_reversed__doc__},
    {"move_to_end", (PyCFunction)(void(*)(void))odict_move_to_end,
     METH_FASTCALL | METH_KEYWORDS, "Move an existing key to the first or last position."},
    {"insert_before", (PyCFunction)(void(*)(void))odict_insert_before, METH_FASTCALL,
     "Insert a new entry before anchor."},
    {"insert_after", (PyCFunction)(void(*)(void))odict_insert_after, METH_FASTCALL,
     "Insert a new entry after anchor."},
    {"move_before", (PyCFunction)(void(*)(void))odict_move_before, METH_FASTCALL,
     "Move an existing entry before anchor."},
    {"move_after", (PyCFunction)(void(*)(void))odict_move_after, METH_FASTCALL,
     "Move an existing entry after anchor."},
    {"peek_before", (PyCFunction)(void(*)(void))odict_peek_before, METH_FASTCALL,
     "Return the key preceding the anchor, or the default if missing."},
    {"peek_after", (PyCFunction)(void(*)(void))odict_peek_after, METH_FASTCALL,
     "Return the key following the anchor, or the default if missing."},
    {"rename_key", (PyCFunction)(void(*)(void))odict_rename_key, METH_FASTCALL,
     "rename_key($self, old, new, /)\n--\n\nRename a key without moving its entry."},
    {"swap", (PyCFunction)(void(*)(void))odict_swap, METH_FASTCALL,
     "Exchange the positions of two existing keys."},
    {NULL},
};

/* ----------------------------------------------
 * OrderedDict members
 */

/* tp_getset */

static PyGetSetDef odict_getset[] = {
    {"__dict__", PyObject_GenericGetDict, PyObject_GenericSetDict},
    {NULL}
};

/* ----------------------------------------------
 * OrderedDict type slot methods
 */

/* tp_dealloc */

static void
odict_dealloc(PyObject *op)
{
    PyTypeObject *type = Py_TYPE(op);
    OrderedDictObject *self = ODICT_CAST(op);
    PyObject_GC_UnTrack(self);

    Py_CLEAR(self->od_inst_dict);
    if (self->od_weakreflist != NULL) {
        PyObject_ClearWeakRefs(op);
    }

    odict_clear_nodes(self);
    PyDict_Type.tp_dealloc((PyObject *)self);
    Py_DECREF(type);
}

/* tp_repr */

static PyObject *
odict_repr(PyObject *op)
{
    OrderedDictObject *self = ODICT_CAST(op);
    int i;
    PyObject *result = NULL, *dcopy = NULL;

    if (PyDict_GET_SIZE(self) == 0) {
        PyObject *name = PyType_GetName(Py_TYPE(self));
        PyObject *empty = name == NULL ? NULL : PyUnicode_FromFormat("%U()", name);
        Py_XDECREF(name);
        return empty;
    }

    i = Py_ReprEnter((PyObject *)self);
    if (i != 0) {
        return i > 0 ? PyUnicode_FromString("...") : NULL;
    }

    PyObject *items = odictiter_new(self, ODICT_ITER_ITEMS);
    if (items == NULL) {
        goto Done;
    }
    dcopy = PyObject_CallOneArg((PyObject *)&PyDict_Type, items);
    Py_DECREF(items);
    if (dcopy == NULL) {
        goto Done;
    }

    PyObject *name = PyType_GetName(Py_TYPE(self));
    if (name != NULL) {
        result = PyUnicode_FromFormat("%U(%R)", name, dcopy);
        Py_DECREF(name);
    }
    Py_DECREF(dcopy);

Done:
    Py_ReprLeave((PyObject *)self);
    return result;
}

/* tp_doc */

PyDoc_STRVAR(odict_doc,
        "Dictionary that remembers insertion order");

/* tp_traverse */

static int
odict_traverse(PyObject *op, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(op));
    OrderedDictObject *od = ODICT_CAST(op);
    OrderedDictNode *node;

    Py_VISIT(od->od_inst_dict);
    ODICT_FOREACH(od, node) {
        Py_VISIT(ODICT_NODE_KEY(node));
    }
    return PyDict_Type.tp_traverse((PyObject *)od, visit, arg);
}

/* tp_clear */

static int
odict_tp_clear_lock_held(PyObject *op)
{
    OrderedDictObject *od = ODICT_CAST(op);
    od->od_state |= ODICT_BUSY;
    odict_clear_nodes(od);
    PyDict_Clear(op);
    Py_CLEAR(od->od_inst_dict);
    odict_end_mutation(od);
    return 0;
}

static int
odict_tp_clear(PyObject *op)
{
    int result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_tp_clear_lock_held(op);
    Py_END_CRITICAL_SECTION();
    return result;
}

/* tp_richcompare */

static PyObject *
odict_richcompare(PyObject *self, PyObject *other, int op)
{
    if (!OrderedDict_Check(self) || !PyAnyDict_Check(other)) {
        Py_RETURN_NOTIMPLEMENTED;
    }

    if (op == Py_EQ || op == Py_NE) {
        PyObject *res, *cmp;
        int eq;

        cmp = PyDict_Type.tp_richcompare(self, other, op);
        if (cmp == NULL)
            return NULL;
        if (!OrderedDict_Check(other))
            return cmp;
        if (op == Py_EQ && cmp == Py_False)
            return cmp;
        if (op == Py_NE && cmp == Py_True)
            return cmp;
        Py_DECREF(cmp);

        /* Try comparing odict keys. */
        eq = odict_keys_equal(ODICT_CAST(self), ODICT_CAST(other));
        if (eq < 0)
            return NULL;

        res = (eq == (op == Py_EQ)) ? Py_True : Py_False;
        return Py_NewRef(res);
    } else {
        Py_RETURN_NOTIMPLEMENTED;
    }
}

/* tp_iter */

static PyObject *
odict_iter(PyObject *op)
{
    return odictiter_new(ODICT_CAST(op), ODICT_ITER_KEYS);
}

/* tp_init */

static int
odict_init(PyObject *self, PyObject *args, PyObject *kwds)
{
    Py_ssize_t nargs = PyTuple_GET_SIZE(args);
    if (nargs > 1) {
        PyErr_Format(PyExc_TypeError, "expected at most 1 argument, got %zd", nargs);
        return -1;
    }
    if (nargs == 1 && odict_merge(self, PyTuple_GET_ITEM(args, 0)) < 0) {
        return -1;
    }
    if (kwds != NULL && PyDict_GET_SIZE(kwds) != 0) {
        PyObject *items = PyDict_Items(kwds);
        if (items == NULL) {
            return -1;
        }
        int result = odict_merge_pairs(self, items);
        Py_DECREF(items);
        return result;
    }
    return 0;
}

/* OrderedDictType */

static PyMemberDef odict_members[] = {
    {"__dictoffset__", Py_T_PYSSIZET, offsetof(OrderedDictObject, od_inst_dict), Py_READONLY},
    {"__weaklistoffset__", Py_T_PYSSIZET, offsetof(OrderedDictObject, od_weakreflist), Py_READONLY},
    {NULL},
};

static PyType_Slot OrderedDictType_slots[] = {
    {Py_tp_dealloc, (void *)odict_dealloc},
    {Py_tp_repr, (void *)odict_repr},
    {Py_nb_or, (void *)odict_or},
    {Py_nb_inplace_or, (void *)odict_ior},
    {Py_mp_ass_subscript, (void *)odict_mp_ass_sub},
    {Py_tp_doc, (void *)odict_doc},
    {Py_tp_traverse, (void *)odict_traverse},
    {Py_tp_clear, (void *)odict_tp_clear},
    {Py_tp_richcompare, (void *)odict_richcompare},
    {Py_tp_iter, (void *)odict_iter},
    {Py_tp_methods, (void *)odict_methods},
    {Py_tp_getset, (void *)odict_getset},
    {Py_tp_init, (void *)odict_init},
    {Py_tp_alloc, (void *)PyType_GenericAlloc},
    {Py_tp_members, (void *)odict_members},
    {Py_tp_token, (void *)&odict_token},
    {0, NULL},
};

static PyType_Spec OrderedDictType_spec = {
    .name = "collex.OrderedDict",
    .basicsize = sizeof(OrderedDictObject),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = OrderedDictType_slots,
};

/* The guard is held, key is absent, and next is live or NULL for append. */
static int
odict_insert_hash(OrderedDictObject *od, PyObject *key, PyObject *value,
                  Py_hash_t hash, OrderedDictNode *next)
{
    OrderedDictNode *node = PyMem_Malloc(sizeof(*node));
    if (node == NULL) {
        PyErr_NoMemory();
        return -1;
    }
    Py_ssize_t used = od->od_dict.ma_used;
    int status = odict_dict_setitem_known_hash((PyObject *)od, key, value, hash);
    if (status < 0 || od->od_dict.ma_used == used) {
        PyMem_Free(node);
        return status;
    }
    node->key = Py_NewRef(key);
    node->hash = hash;
    if (odict_index_is_current(od)) {
        od->od_nodes[od->od_dict.ma_keys->dk_nentries - 1] = node;
    }
    odict_insert_node_before(od, node, next);
    return 0;
}

static int
odict_setitem_hash(PyObject *op, PyObject *key, PyObject *value, Py_hash_t hash)
{
    if (odict_find_node_hash(ODICT_CAST(op), key, hash, NULL) != NULL) {
        return odict_dict_setitem_known_hash(op, key, value, hash);
    }
    return PyErr_Occurred() ? -1 : odict_insert_hash(ODICT_CAST(op), key, value, hash, NULL);
}

static int
odict_setitem_lock_held(PyObject *op, PyObject *key, PyObject *value)
{
    OrderedDictObject *od = ODICT_CAST(op);
    if (odict_begin_mutation(od) < 0) {
        return -1;
    }
    Py_hash_t hash = PyObject_Hash(key);
    int result = hash == -1 ? -1 : odict_setitem_hash(op, key, value, hash);
    odict_end_mutation(od);
    return result;
}

static int
odict_setitem(PyObject *op, PyObject *key, PyObject *value)
{
    int result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_setitem_lock_held(op, key, value);
    Py_END_CRITICAL_SECTION();
    return result;
}

static int
odict_delitem_lock_held(PyObject *op, PyObject *key)
{
    OrderedDictObject *od = ODICT_CAST(op);
    if (odict_begin_mutation(od) < 0) {
        return -1;
    }
    Py_ssize_t index;
    OrderedDictNode *node = odict_find_node(od, key, &index);
    PyObject *value = NULL;
    int result;
    if (node != NULL) {
        result = odict_pop_query(od, node, index, key, &value);
    }
    else {
        result = PyErr_Occurred() ? -1 : 0;
    }
    if (result == 0) {
        odict_key_error(key);
        result = -1;
    }
    odict_end_mutation(od);
    Py_XDECREF(value);
    return result < 0 ? -1 : 0;
}

static int
odict_delitem(PyObject *op, PyObject *key)
{
    int result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)op);
    result = odict_delitem_lock_held(op, key);
    Py_END_CRITICAL_SECTION();
    return result;
}

/* -------------------------------------------
 * The OrderedDict views (keys/values/items)
 */

typedef struct {
    PyObject_HEAD
    int kind;
    OrderedDictObject *di_odict;
    PyObject *di_result;
    Py_ssize_t di_size;
    size_t di_version;
    OrderedDictNode *di_current;
} OrderedDictIterObject;


static int
odictiter_clear(PyObject *op)
{
    OrderedDictIterObject *it = (OrderedDictIterObject *)op;
    it->di_current = NULL;
    Py_CLEAR(it->di_odict);
    Py_CLEAR(it->di_result);
    return 0;
}

static void
odictiter_dealloc(PyObject *op)
{
    PyTypeObject *type = Py_TYPE(op);
    OrderedDictIterObject *it = (OrderedDictIterObject*)op;
    PyObject_GC_UnTrack(it);
    odictiter_clear(op);
    PyObject_GC_Del(it);
    Py_DECREF(type);
}

static int
odictiter_traverse(PyObject *op, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(op));
    OrderedDictIterObject *it = (OrderedDictIterObject*)op;
    Py_VISIT(it->di_odict);
    Py_VISIT(it->di_result);
    return 0;
}

/* A node is valid only while the mapping's order version matches. */
static PyObject *
odictiter_nextkey(OrderedDictIterObject *it, Py_hash_t *hash)
{
    if (it->di_odict == NULL) {
        return NULL;
    }
    PyObject *key = NULL;
    OrderedDictNode *node;
    int reversed = it->kind & ODICT_ITER_REVERSED;

    if (it->di_current == NULL)
        goto done;  /* We're already done. */

    /* Check for unsupported changes. */
    if (odict_version(it->di_odict) != it->di_version) {
        PyErr_SetString(PyExc_RuntimeError,
                        "OrderedDict mutated during iteration");
        goto done;
    }
    if (it->di_size != PyDict_GET_SIZE(it->di_odict)) {
        PyErr_SetString(PyExc_RuntimeError,
                        "OrderedDict changed size during iteration");
        it->di_size = -1; /* Make this state sticky */
        return NULL;
    }

    node = it->di_current;
    key = Py_NewRef(node->key);
    *hash = node->hash;
    it->di_current = reversed ? node->prev : node->next;

    return key;

done:
    it->di_current = NULL;
    Py_CLEAR(it->di_odict);
    return key;
}

static PyObject *
odictiter_next_lock_held(OrderedDictIterObject *it)
{
    Py_hash_t hash;
    PyObject *key = odictiter_nextkey(it, &hash);

    if (key == NULL)
        return NULL;

    /* Handle the keys case. */
    if (! (it->kind & ODICT_ITER_VALUES)) {
        return key;
    }

    /* A canonical probe avoids calling equality with the iterator locked. */
    PyDictKeysObject *keys = it->di_odict->od_dict.ma_keys;
    Py_ssize_t index = odict_dict_find_entry(keys, key, hash);
    PyObject *value = index < 0 ? NULL :
        Py_NewRef(DK_IS_UNICODE(keys) ? DK_UNICODE_ENTRIES(keys)[index].me_value :
                                      DK_ENTRIES(keys)[index].me_value);
    if (value == NULL) {
        if (!PyErr_Occurred())
            odict_key_error(key);
        Py_DECREF(key);
        goto error;
    }

    /* Handle the values case. */
    if (!(it->kind & ODICT_ITER_KEYS)) {
        Py_DECREF(key);
        return value;
    }

    return itemsiter_result(it->di_result, key, value);

error:
    it->di_current = NULL;
    Py_CLEAR(it->di_odict);
    return NULL;
}

static PyObject *
odictiter_next(OrderedDictIterObject *it)
{
    OrderedDictObject *owner;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)it);
    owner = (OrderedDictObject *)Py_XNewRef(it->di_odict);
    Py_END_CRITICAL_SECTION();
    if (owner == NULL) {
        return NULL;
    }

    PyObject *result = NULL;
    Py_BEGIN_CRITICAL_SECTION2((PyObject *)it, (PyObject *)owner);
    if (it->di_odict != NULL) {
        result = odictiter_next_lock_held(it);
    }
    Py_END_CRITICAL_SECTION2();
    Py_DECREF(owner);
    return result;
}

static PyObject *
odictiter_iternext(PyObject *op)
{
    return odictiter_next((OrderedDictIterObject *)op);
}

PyDoc_STRVAR(reduce_doc, "Return state information for pickling");

static PyObject *
odictiter_reduce(PyObject *op, PyObject *Py_UNUSED(ignored))
{
    OrderedDictIterObject *di = (OrderedDictIterObject*)op;

    OrderedDictIterObject *snapshot = PyObject_GC_New(OrderedDictIterObject, Py_TYPE(di));
    if (snapshot == NULL) {
        return NULL;
    }
    Py_BEGIN_CRITICAL_SECTION(op);
    snapshot->kind = di->kind;
    snapshot->di_odict = (OrderedDictObject *)Py_XNewRef(di->di_odict);
    snapshot->di_result = Py_XNewRef(di->di_result);
    snapshot->di_size = di->di_size;
    snapshot->di_version = di->di_version;
    snapshot->di_current = di->di_current;
    Py_END_CRITICAL_SECTION();
    PyObject_GC_Track(snapshot);
    PyObject *list = PySequence_List((PyObject *)snapshot);
    Py_DECREF(snapshot);
    if (list == NULL) {
        return NULL;
    }
    PyObject *builtins = PyImport_ImportModule("builtins");
    PyObject *iter = builtins == NULL ? NULL : PyObject_GetAttrString(builtins, "iter");
    Py_XDECREF(builtins);
    if (iter == NULL) {
        Py_DECREF(list);
        return NULL;
    }
    return Py_BuildValue("N(N)", iter, list);
}

static PyMethodDef odictiter_methods[] = {
    {"__reduce__", odictiter_reduce, METH_NOARGS, reduce_doc},
    {NULL,              NULL}           /* sentinel */
};

static PyType_Slot OrderedIteratorType_slots[] = {
    {Py_tp_dealloc, (void *)odictiter_dealloc},
    {Py_tp_getattro, (void *)PyObject_GenericGetAttr},
    {Py_tp_traverse, (void *)odictiter_traverse},
    {Py_tp_clear, (void *)odictiter_clear},
    {Py_tp_iter, (void *)PyObject_SelfIter},
    {Py_tp_iternext, (void *)odictiter_iternext},
    {Py_tp_methods, (void *)odictiter_methods},
    {0, NULL},
};

static PyType_Spec OrderedIteratorType_spec = {
    .name = "collex.odict_iterator",
    .basicsize = sizeof(OrderedDictIterObject),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_IMMUTABLETYPE | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .slots = OrderedIteratorType_slots,
};

static PyObject *
odictiter_new(OrderedDictObject *od, int kind)
{
    OrderedDictIterObject *di;
    OrderedDictNode *node;
    int reversed = kind & ODICT_ITER_REVERSED;
    PyObject *result = NULL;
    if ((kind & ODICT_ITER_ITEMS) == ODICT_ITER_ITEMS) {
        result = _PyTuple_FromPair(Py_None, Py_None);
        if (result == NULL) {
            return NULL;
        }
    }
    di = PyObject_GC_New(OrderedDictIterObject, ordered_get_state((PyObject *)od)->iterator_type);
    if (di == NULL) {
        Py_XDECREF(result);
        return NULL;
    }
    di->kind = kind;
    di->di_result = result;
    Py_BEGIN_CRITICAL_SECTION((PyObject *)od);
    node = reversed ? ODICT_LAST(od) : ODICT_FIRST(od);
    di->di_current = node;
    di->di_size = PyDict_GET_SIZE(od);
    di->di_version = odict_version(od);
    Py_END_CRITICAL_SECTION();
    di->di_odict = (OrderedDictObject*)Py_NewRef(od);

    PyObject_GC_Track(di);
    return (PyObject *)di;
}

/* Keep the native dictionary views for membership and set algebra, and use
   the ordering list for iteration. CPython's view types cannot be heap bases. */
typedef struct {
    PyObject_HEAD
    _PyDictViewObject *native;
    int kind;
} OrderedDictView;

static int
odictview_traverse(OrderedDictView *view, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(view));
    Py_VISIT(view->native);
    return 0;
}

static int
odictview_clear(OrderedDictView *view)
{
    Py_CLEAR(view->native);
    return 0;
}

static void
odictview_dealloc(OrderedDictView *view)
{
    PyTypeObject *type = Py_TYPE(view);
    PyObject_GC_UnTrack(view);
    odictview_clear(view);
    PyObject_GC_Del(view);
    Py_DECREF(type);
}

static OrderedDictObject *
odictview_owner(OrderedDictView *view)
{
    return view->native == NULL ? NULL : ODICT_CAST(view->native->dv_dict);
}

static PyObject *
odictview_iter(OrderedDictView *view)
{
    OrderedDictObject *od = odictview_owner(view);
    if (od == NULL) {
        PyObject *empty = PyTuple_New(0);
        if (empty == NULL) {
            return NULL;
        }
        PyObject *iter = PyObject_GetIter(empty);
        Py_DECREF(empty);
        return iter;
    }
    return odictiter_new(od, view->kind);
}

static PyObject *
odictview_reversed(OrderedDictView *view, PyObject *Py_UNUSED(ignored))
{
    OrderedDictObject *od = odictview_owner(view);
    return od == NULL ? odictview_iter(view) : odictiter_new(od, view->kind | ODICT_ITER_REVERSED);
}

static Py_ssize_t
odictview_len(OrderedDictView *view)
{
    OrderedDictObject *od = odictview_owner(view);
    return od == NULL ? 0 : PyDict_GET_SIZE(od);
}

static int
odictview_contains(OrderedDictView *view, PyObject *item)
{
    return view->native == NULL ? 0 : PySequence_Contains((PyObject *)view->native, item);
}

static PyObject *
odictview_repr(OrderedDictView *view)
{
    PyObject *self = (PyObject *)view;
    int entered = Py_ReprEnter(self);
    if (entered != 0) {
        return entered < 0 ? NULL : PyUnicode_FromString("...");
    }
    PyObject *items = PySequence_List(self);
    PyObject *result = items == NULL ? NULL :
        PyUnicode_FromFormat("%s(%R)", Py_TYPE(view)->tp_name, items);
    Py_XDECREF(items);
    Py_ReprLeave(self);
    return result;
}

static PyObject *
odictview_mapping(OrderedDictView *view, void *Py_UNUSED(closure))
{
    OrderedDictObject *od = odictview_owner(view);
    if (od == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "OrderedDict view has been cleared");
        return NULL;
    }
    return PyDictProxy_New((PyObject *)od);
}

static PyObject *
odictview_unwrap(PyObject *op)
{
    if (PyType_GetSlot(Py_TYPE(op), Py_tp_token) == &odict_setview_token) {
        _PyDictViewObject *native = ((OrderedDictView *)op)->native;
        if (native == NULL) {
            PyErr_SetString(PyExc_RuntimeError, "OrderedDict view has been cleared");
        }
        return (PyObject *)native;
    }
    return op;
}

static PyObject *
odictview_richcompare(PyObject *left, PyObject *right, int op)
{
    PyObject *native = odictview_unwrap(left);
    PyObject *other = odictview_unwrap(right);
    return native == NULL || other == NULL ? NULL :
        Py_TYPE(native)->tp_richcompare(native, other, op);
}

static PyObject *
odictview_isdisjoint(OrderedDictView *view, PyObject *other)
{
    if (view->native == NULL) {
        Py_RETURN_TRUE;
    }
    other = odictview_unwrap(other);
    return other == NULL ? NULL :
        PyObject_CallMethod((PyObject *)view->native, "isdisjoint", "O", other);
}

static PyObject *
odictview_setop(PyObject *left, PyObject *right, binaryfunc op)
{
    left = odictview_unwrap(left);
    right = odictview_unwrap(right);
    return left == NULL || right == NULL ? NULL : op(left, right);
}

static PyObject *
odictview_and(PyObject *left, PyObject *right)
{
    return odictview_setop(left, right, PyNumber_And);
}

static PyObject *
odictview_or(PyObject *left, PyObject *right)
{
    return odictview_setop(left, right, PyNumber_Or);
}

static PyObject *
odictview_sub(PyObject *left, PyObject *right)
{
    return odictview_setop(left, right, PyNumber_Subtract);
}

static PyObject *
odictview_xor(PyObject *left, PyObject *right)
{
    return odictview_setop(left, right, PyNumber_Xor);
}

static PyMethodDef odictview_methods[] = {
    {"__reversed__", (PyCFunction)odictview_reversed, METH_NOARGS, NULL},
    {NULL},
};

static PyMethodDef odict_setview_methods[] = {
    {"__reversed__", (PyCFunction)odictview_reversed, METH_NOARGS, NULL},
    {"isdisjoint", (PyCFunction)odictview_isdisjoint, METH_O, NULL},
    {NULL},
};

static PyGetSetDef odictview_getset[] = {
    {"mapping", (getter)odictview_mapping, NULL, "read-only proxy for the mapping", NULL},
    {NULL},
};

#define ODICT_VIEW_SLOTS \
    {Py_tp_dealloc, (void *)odictview_dealloc}, \
    {Py_tp_traverse, (void *)odictview_traverse}, \
    {Py_tp_clear, (void *)odictview_clear}, \
    {Py_tp_iter, (void *)odictview_iter}, \
    {Py_tp_repr, (void *)odictview_repr}, \
    {Py_tp_getset, odictview_getset}, \
    {Py_sq_length, (void *)odictview_len}

static PyType_Slot odict_setview_slots[] = {
    ODICT_VIEW_SLOTS,
    {Py_tp_token, &odict_setview_token},
    {Py_tp_methods, odict_setview_methods},
    {Py_tp_hash, (void *)PyObject_HashNotImplemented},
    {Py_tp_richcompare, (void *)odictview_richcompare},
    {Py_sq_contains, (void *)odictview_contains},
    {Py_nb_and, (void *)odictview_and},
    {Py_nb_or, (void *)odictview_or},
    {Py_nb_subtract, (void *)odictview_sub},
    {Py_nb_xor, (void *)odictview_xor},
    {0, NULL},
};

static PyType_Slot odict_values_slots[] = {
    ODICT_VIEW_SLOTS,
    {Py_tp_methods, odictview_methods},
    {0, NULL},
};

#define ODICT_VIEW_SPEC(view_name, view_slots) { \
    .name = "collex." view_name, \
    .basicsize = sizeof(OrderedDictView), \
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_IMMUTABLETYPE | \
             Py_TPFLAGS_DISALLOW_INSTANTIATION, \
    .slots = view_slots, \
}

static PyType_Spec OrderedKeysType_spec = ODICT_VIEW_SPEC("odict_keys", odict_setview_slots);
static PyType_Spec OrderedItemsType_spec = ODICT_VIEW_SPEC("odict_items", odict_setview_slots);
static PyType_Spec OrderedValuesType_spec = ODICT_VIEW_SPEC("odict_values", odict_values_slots);

static PyObject *
odictview_new(PyObject *op, PyTypeObject *type, PyTypeObject *native_type, int kind)
{
    /* Construct the native view as in CPython's _PyDictView_New. */
    _PyDictViewObject *native = PyObject_GC_New(_PyDictViewObject, native_type);
    if (native == NULL) {
        return NULL;
    }
    native->dv_dict = (PyDictObject *)Py_NewRef(op);
    PyObject_GC_Track(native);
    OrderedDictView *view = PyObject_GC_New(OrderedDictView, type);
    if (view == NULL) {
        Py_DECREF(native);
        return NULL;
    }
    view->native = native;
    view->kind = kind;
    PyObject_GC_Track(view);
    return (PyObject *)view;
}

static PyObject *
odictkeys_new(PyObject *od, PyObject *Py_UNUSED(ignored))
{
    return odictview_new(od, ordered_get_state(od)->keys_type, &PyDictKeys_Type, ODICT_ITER_KEYS);
}

static PyObject *
odictitems_new(PyObject *od, PyObject *Py_UNUSED(ignored))
{
    return odictview_new(od, ordered_get_state(od)->items_type, &PyDictItems_Type, ODICT_ITER_ITEMS);
}

static PyObject *
odictvalues_new(PyObject *od, PyObject *Py_UNUSED(ignored))
{
    return odictview_new(od, ordered_get_state(od)->values_type, &PyDictValues_Type, ODICT_ITER_VALUES);
}

/* update() */

static int
odict_merge_pairs(PyObject *self, PyObject *iterable)
{
    PyObject *it = PyObject_GetIter(iterable);
    if (it == NULL) {
        return -1;
    }

    int res = 0;
    PyObject *pair;
    while ((pair = PyIter_Next(it)) != NULL) {
        if (PyTuple_CheckExact(pair) && PyTuple_GET_SIZE(pair) == 2) {
            /* Keep the tuple alive across the setter callback. */
            res = PyObject_SetItem(self, PyTuple_GET_ITEM(pair, 0), PyTuple_GET_ITEM(pair, 1));
            Py_DECREF(pair);
            if (res < 0 || PyErr_Occurred()) {
                break;
            }
            continue;
        }

        PyObject *key = NULL, *value = NULL;
        PyObject *pair_iterator = PyObject_GetIter(pair);
        if (pair_iterator == NULL)
            goto Done;

        key = PyIter_Next(pair_iterator);
        if (key == NULL) {
            if (!PyErr_Occurred())
                PyErr_SetString(PyExc_ValueError,
                                "need more than 0 values to unpack");
            goto Done;
        }

        value = PyIter_Next(pair_iterator);
        if (value == NULL) {
            if (!PyErr_Occurred())
                PyErr_SetString(PyExc_ValueError,
                                "need more than 1 value to unpack");
            goto Done;
        }

        PyObject *unexpected = PyIter_Next(pair_iterator);
        if (unexpected != NULL) {
            Py_DECREF(unexpected);
            PyErr_SetString(PyExc_ValueError,
                            "too many values to unpack (expected 2)");
            goto Done;
        }
        else if (PyErr_Occurred())
            goto Done;

        res = PyObject_SetItem(self, key, value);

Done:
        Py_DECREF(pair);
        Py_XDECREF(pair_iterator);
        Py_XDECREF(key);
        Py_XDECREF(value);
        if (res < 0 || PyErr_Occurred()) {
            break;
        }
    }
    Py_DECREF(it);

    return res < 0 || PyErr_Occurred() ? -1 : 0;
}

static int
odict_merge(PyObject *self, PyObject *other)
{
    int res = 0;
    if (PyAnyDict_CheckExact(other)) {
        /* The receiver can mutate the source during assignment. */
        PyObject *items = PyDict_Items(other);
        if (items == NULL) {
            return -1;
        }
        res = odict_merge_pairs(self, items);
        Py_DECREF(items);
        return res;
    }
    PyObject *func;
    if (PyObject_GetOptionalAttrString(other, "keys", &func) < 0) {
        return -1;
    }
    if (func != NULL) {
        PyObject *keys = PyObject_CallNoArgs(func);
        Py_DECREF(func);
        if (keys == NULL) {
            return -1;
        }
        PyObject *iterator = PyObject_GetIter(keys);
        Py_DECREF(keys);
        if (iterator == NULL) {
            return -1;
        }
        PyObject *key;
        while (res == 0 && (key = PyIter_Next(iterator))) {
            PyObject *value = PyObject_GetItem(other, key);
            if (value != NULL) {
                res = PyObject_SetItem(self, key, value);
                Py_DECREF(value);
            }
            else {
                res = -1;
            }
            Py_DECREF(key);
        }
        Py_DECREF(iterator);
        if (res != 0 || PyErr_Occurred()) {
            return -1;
        }
        return 0;
    }
    if (PyObject_GetOptionalAttrString(other, "items", &func) < 0) {
        return -1;
    }
    if (func != NULL) {
        PyObject *items = PyObject_CallNoArgs(func);
        Py_DECREF(func);
        if (items == NULL) {
            return -1;
        }
        res = odict_merge_pairs(self, items);
        Py_DECREF(items);
        return res;
    }
    return odict_merge_pairs(self, other);
}

static PyObject *
odict_update(PyObject *self, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    if (nargs > 1) {
        PyErr_Format(PyExc_TypeError, "update() takes at most 1 positional argument (%zd given)", nargs);
        return NULL;
    }
    if (nargs == 1 && odict_merge(self, args[0]) < 0) {
        return NULL;
    }
    if (kwnames != NULL) {
        Py_ssize_t nkwargs = PyTuple_GET_SIZE(kwnames);
        for (Py_ssize_t i = 0; i < nkwargs; ++i) {
            if (PyObject_SetItem(self, PyTuple_GET_ITEM(kwnames, i), args[nargs + i]) < 0) {
                return NULL;
            }
        }
    }
    Py_RETURN_NONE;
}

static int
ordered_module_traverse(PyObject *module, visitproc visit, void *arg)
{
    ordered_state *state = PyModule_GetState(module);
    Py_VISIT(state->iterator_type);
    Py_VISIT(state->keys_type);
    Py_VISIT(state->items_type);
    Py_VISIT(state->values_type);
    return 0;
}

static int
ordered_module_clear(PyObject *module)
{
    ordered_state *state = PyModule_GetState(module);
    Py_CLEAR(state->iterator_type);
    Py_CLEAR(state->keys_type);
    Py_CLEAR(state->items_type);
    Py_CLEAR(state->values_type);
    return 0;
}

static void
ordered_module_free(void *module)
{
    ordered_module_clear(module);
}

static int
ordered_module_exec(PyObject *module)
{
    ordered_state *state = PyModule_GetState(module);
    PyObject *type = PyType_FromModuleAndSpec(module, &OrderedDictType_spec, (PyObject *)&PyDict_Type);
    if (type == NULL) {
        return -1;
    }
    int status = PyModule_AddType(module, (PyTypeObject *)type);
    Py_DECREF(type);
    if (status < 0) {
        return -1;
    }
    state->iterator_type = (PyTypeObject *)PyType_FromModuleAndSpec(module, &OrderedIteratorType_spec, NULL);
    if (state->iterator_type == NULL) {
        return -1;
    }
    PyType_Spec *specs[] = {&OrderedKeysType_spec, &OrderedItemsType_spec, &OrderedValuesType_spec};
    PyTypeObject **types[] = {&state->keys_type, &state->items_type, &state->values_type};
    for (int i = 0; i < 3; i++) {
        *types[i] = (PyTypeObject *)PyType_FromModuleAndSpec(module, specs[i], NULL);
        if (*types[i] == NULL || PyModule_AddType(module, *types[i]) < 0) {
            return -1;
        }
    }
    return 0;
}

static PyModuleDef_Slot ordered_module_slots[] = {
    {Py_mod_exec, ordered_module_exec},
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL},
};

static struct PyModuleDef ordered_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_ordered",
    .m_size = sizeof(ordered_state),
    .m_slots = ordered_module_slots,
    .m_traverse = ordered_module_traverse,
    .m_clear = ordered_module_clear,
    .m_free = ordered_module_free,
};

PyMODINIT_FUNC
PyInit__ordered(void)
{
    return PyModuleDef_Init(&ordered_module);
}
