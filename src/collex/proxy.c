#include <Python.h>

typedef struct {
    PyObject_HEAD
    PyObject *source;
} Proxy;

typedef struct {
    PyObject *set_abc;
} proxy_state;

static struct PyModuleDef proxy_module;
static PyTypeObject SetProxyType;

static int
proxy_traverse(Proxy *proxy, visitproc visit, void *arg)
{
    Py_VISIT(proxy->source);
    return 0;
}

static int
proxy_clear(Proxy *proxy)
{
    Py_CLEAR(proxy->source);
    return 0;
}

static void
proxy_dealloc(Proxy *proxy)
{
    PyObject_GC_UnTrack(proxy);
    proxy_clear(proxy);
    Py_TYPE(proxy)->tp_free((PyObject *)proxy);
}

static PyObject *
proxy_argument(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *source;
    if (!PyArg_UnpackTuple(args, type->tp_name, 1, 1, &source)) {
        return NULL;
    }
    if (kwargs != NULL && PyDict_Size(kwargs) != 0) {
        PyErr_Format(PyExc_TypeError, "%s takes no keyword arguments", type->tp_name);
        return NULL;
    }
    return source;
}

static PyObject *
proxy_new(PyTypeObject *type, PyObject *source)
{
    Proxy *proxy = (Proxy *)type->tp_alloc(type, 0);
    if (proxy != NULL) {
        proxy->source = Py_NewRef(source);
    }
    return (PyObject *)proxy;
}

static PyObject *
sequence_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *source = proxy_argument(type, args, kwargs);
    if (source == NULL) {
        return NULL;
    }
    if (PyAnyDict_Check(source) || !PySequence_Check(source)) {
        PyErr_SetString(PyExc_TypeError, "SequenceProxy requires a sequence");
        return NULL;
    }
    return proxy_new(type, source);
}

static PyObject *
proxy_iterator_next(Proxy *iterator)
{
    if (iterator->source == NULL) {
        return NULL;
    }
    return PyIter_Next(iterator->source);
}

static PyTypeObject ProxyIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex._native._ProxyIterator",
    .tp_basicsize = sizeof(Proxy),
    .tp_dealloc = (destructor)proxy_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_traverse = (traverseproc)proxy_traverse,
    .tp_clear = (inquiry)proxy_clear,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = (iternextfunc)proxy_iterator_next,
};

static PyObject *
proxy_wrap_iterator(PyObject *source)
{
    if (source == NULL) {
        return NULL;
    }
    // For example, reducing a raw list iterator exposes the backing list.
    Proxy *iterator = (Proxy *)ProxyIteratorType.tp_alloc(&ProxyIteratorType, 0);
    if (iterator == NULL) {
        Py_DECREF(source);
        return NULL;
    }
    iterator->source = source;
    return (PyObject *)iterator;
}

static PyObject *
proxy_iter(Proxy *proxy)
{
    return proxy_wrap_iterator(PyObject_GetIter(proxy->source));
}

static PyObject *
sequence_reversed(Proxy *proxy, PyObject *ignored)
{
    return proxy_wrap_iterator(PyObject_CallOneArg((PyObject *)&PyReversed_Type, proxy->source));
}

static Py_ssize_t
proxy_len(Proxy *proxy)
{
    return PyObject_Length(proxy->source);
}

static int
proxy_contains(Proxy *proxy, PyObject *value)
{
    return PySequence_Contains(proxy->source, value);
}

static PyObject *
proxy_repr(Proxy *proxy)
{
    int entered = Py_ReprEnter((PyObject *)proxy);
    if (entered < 0) {
        return NULL;
    }
    if (entered > 0) {
        return PyUnicode_FromString("...");
    }
    PyObject *name = PyType_GetName(Py_TYPE(proxy));
    PyObject *result = name == NULL ? NULL : PyUnicode_FromFormat("%U(%R)", name, proxy->source);
    Py_XDECREF(name);
    Py_ReprLeave((PyObject *)proxy);
    return result;
}

static PyObject *
sequence_get(Proxy *proxy, PyObject *index)
{
    return PyObject_GetItem(proxy->source, index);
}

static PyObject *
sequence_item(Proxy *proxy, Py_ssize_t index)
{
    return PySequence_GetItem(proxy->source, index);
}

static PyObject *
sequence_count(Proxy *proxy, PyObject *value)
{
    PyObject *method;
    int found = PyObject_GetOptionalAttrString(proxy->source, "count", &method);
    if (found < 0) {
        return NULL;
    }
    if (found) {
        PyObject *result = PyObject_CallOneArg(method, value);
        Py_DECREF(method);
        return result;
    }
    Py_ssize_t result = PySequence_Count(proxy->source, value);
    return result < 0 ? NULL : PyLong_FromSsize_t(result);
}

static PyObject *
sequence_index(Proxy *proxy, PyObject *args)
{
    PyObject *value, *start_arg = NULL, *stop_arg = NULL;
    if (!PyArg_UnpackTuple(args, "index", 1, 3, &value, &start_arg, &stop_arg)) {
        return NULL;
    }
    PyObject *method;
    int found = PyObject_GetOptionalAttrString(proxy->source, "index", &method);
    if (found < 0) {
        return NULL;
    }
    if (found) {
        PyObject *result = PyObject_CallObject(method, args);
        Py_DECREF(method);
        return result;
    }

    Py_ssize_t start = start_arg == NULL ? 0 : PyNumber_AsSsize_t(start_arg, NULL);
    if (start == -1 && PyErr_Occurred()) {
        return NULL;
    }
    Py_ssize_t stop = stop_arg == NULL ? PY_SSIZE_T_MAX : PyNumber_AsSsize_t(stop_arg, NULL);
    if (stop == -1 && PyErr_Occurred()) {
        return NULL;
    }
    if (start < 0 || stop < 0) {
        Py_ssize_t length = PyObject_Length(proxy->source);
        if (length < 0) {
            return NULL;
        }
        if (start < 0) {
            start += length;
            if (start < 0) {
                start = 0;
            }
        }
        if (stop < 0) {
            stop += length;
        }
    }
    for (Py_ssize_t i = start; i < stop; ++i) {
        PyObject *item = PySequence_GetItem(proxy->source, i);
        if (item == NULL) {
            if (PyErr_ExceptionMatches(PyExc_IndexError)) {
                PyErr_Clear();
                break;
            }
            return NULL;
        }
        int equal = PyObject_RichCompareBool(item, value, Py_EQ);
        Py_DECREF(item);
        if (equal < 0) {
            return NULL;
        }
        if (equal) {
            return PyLong_FromSsize_t(i);
        }
    }
    PyErr_SetString(PyExc_ValueError, "value is not in sequence");
    return NULL;
}

static PyObject *
set_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *source = proxy_argument(type, args, kwargs);
    if (source == NULL) {
        return NULL;
    }
    if (Py_IS_TYPE(source, &SetProxyType)) {
        source = ((Proxy *)source)->source;
    }
    if (!PyAnySet_Check(source)) {
        /* The static type uses the single-phase module in this interpreter. */
        PyObject *module = PyState_FindModule(&proxy_module);
        proxy_state *state = module == NULL ? NULL : PyModule_GetState(module);
        if (state == NULL || state->set_abc == NULL) {
            PyErr_SetString(PyExc_RuntimeError, "SetProxy module state is unavailable");
            return NULL;
        }
        int is_set = PyObject_IsInstance(source, state->set_abc);
        if (is_set <= 0) {
            if (is_set == 0) {
                PyErr_SetString(PyExc_TypeError, "SetProxy requires a set");
            }
            return NULL;
        }
    }
    return proxy_new(type, source);
}

static PyObject *
set_operand(PyObject *object)
{
    return Py_IS_TYPE(object, &SetProxyType) ? ((Proxy *)object)->source : object;
}

/* Like mappingproxy's union, dispatch the operation on the wrapped objects.
   In-place slots are deliberately absent. */
static PyObject *
set_union(PyObject *left, PyObject *right)
{
    return PyNumber_Or(set_operand(left), set_operand(right));
}

static PyObject *
set_intersection(PyObject *left, PyObject *right)
{
    return PyNumber_And(set_operand(left), set_operand(right));
}

static PyObject *
set_difference(PyObject *left, PyObject *right)
{
    return PyNumber_Subtract(set_operand(left), set_operand(right));
}

static PyObject *
set_symmetric_difference(PyObject *left, PyObject *right)
{
    return PyNumber_Xor(set_operand(left), set_operand(right));
}

static PyObject *
set_richcompare(PyObject *left, PyObject *right, int op)
{
    return PyObject_RichCompare(set_operand(left), set_operand(right), op);
}

static PyMethodDef sequence_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__reversed__", (PyCFunction)sequence_reversed, METH_NOARGS, NULL},
    {"count", (PyCFunction)sequence_count, METH_O, NULL},
    {"index", (PyCFunction)sequence_index, METH_VARARGS, NULL},
    {NULL},
};

static PyMethodDef set_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {NULL},
};

static PyMappingMethods sequence_mapping = {
    .mp_length = (lenfunc)proxy_len,
    .mp_subscript = (binaryfunc)sequence_get,
};

static PySequenceMethods sequence_slots = {
    .sq_length = (lenfunc)proxy_len,
    .sq_item = (ssizeargfunc)sequence_item,
    .sq_contains = (objobjproc)proxy_contains,
};

static PySequenceMethods set_sequence = {
    .sq_length = (lenfunc)proxy_len,
    .sq_contains = (objobjproc)proxy_contains,
};

static PyNumberMethods set_number = {
    .nb_subtract = set_difference,
    .nb_and = set_intersection,
    .nb_xor = set_symmetric_difference,
    .nb_or = set_union,
};

static PyTypeObject SequenceProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SequenceProxy",
    .tp_basicsize = sizeof(Proxy),
    .tp_dealloc = (destructor)proxy_dealloc,
    .tp_repr = (reprfunc)proxy_repr,
    .tp_as_sequence = &sequence_slots,
    .tp_as_mapping = &sequence_mapping,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_SEQUENCE,
    .tp_doc = "Live read-only view of a sequence.",
    .tp_traverse = (traverseproc)proxy_traverse,
    .tp_clear = (inquiry)proxy_clear,
    .tp_iter = (getiterfunc)proxy_iter,
    .tp_methods = sequence_methods,
    .tp_new = sequence_new,
};

static PyTypeObject SetProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SetProxy",
    .tp_basicsize = sizeof(Proxy),
    .tp_dealloc = (destructor)proxy_dealloc,
    .tp_repr = (reprfunc)proxy_repr,
    .tp_as_number = &set_number,
    .tp_as_sequence = &set_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_doc = "Live read-only view of a set.",
    .tp_traverse = (traverseproc)proxy_traverse,
    .tp_clear = (inquiry)proxy_clear,
    .tp_richcompare = set_richcompare,
    .tp_iter = (getiterfunc)proxy_iter,
    .tp_methods = set_methods,
    .tp_new = set_new,
};

static int
proxy_module_traverse(PyObject *module, visitproc visit, void *arg)
{
    proxy_state *state = PyModule_GetState(module);
    Py_VISIT(state->set_abc);
    return 0;
}

static int
proxy_module_clear(PyObject *module)
{
    proxy_state *state = PyModule_GetState(module);
    Py_CLEAR(state->set_abc);
    return 0;
}

static void
proxy_module_free(void *module)
{
    proxy_module_clear(module);
}

static struct PyModuleDef proxy_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_proxy",
    .m_size = sizeof(proxy_state),
    .m_traverse = proxy_module_traverse,
    .m_clear = proxy_module_clear,
    .m_free = proxy_module_free,
};

PyMODINIT_FUNC
PyInit__proxy(void)
{
    PyObject *module = PyModule_Create(&proxy_module);
    if (module == NULL) {
        return NULL;
    }
    proxy_state *state = PyModule_GetState(module);
    state->set_abc = PyImport_ImportModuleAttrString("collections.abc", "Set");
    if (state->set_abc == NULL ||
        PyType_Ready(&ProxyIteratorType) < 0 ||
        PyModule_AddType(module, &SequenceProxyType) < 0 ||
        PyModule_AddType(module, &SetProxyType) < 0) {
        Py_CLEAR(module);
    }
    return module;
}
