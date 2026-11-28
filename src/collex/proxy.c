#include <Python.h>

typedef struct {
    PyObject_HEAD
    PyObject *wrapped;
} ProxyObject;

typedef struct {
    PyObject *set_abc;
} proxy_state;

static struct PyModuleDef proxy_module;
static PyTypeObject SetProxyType;

static int
proxy_traverse(ProxyObject *proxy, visitproc visit, void *arg)
{
    Py_VISIT(proxy->wrapped);
    return 0;
}

static int
proxy_clear(ProxyObject *proxy)
{
    Py_CLEAR(proxy->wrapped);
    return 0;
}

static void
proxy_dealloc(ProxyObject *proxy)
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
    ProxyObject *proxy = (ProxyObject *)type->tp_alloc(type, 0);
    if (proxy != NULL) {
        proxy->wrapped = Py_NewRef(source);
    }
    return (PyObject *)proxy;
}

static PyObject *
sequenceproxy_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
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
proxy_iterator_next(ProxyObject *iterator)
{
    if (iterator->wrapped == NULL) {
        return NULL;
    }
    return PyIter_Next(iterator->wrapped);
}

static PyTypeObject ProxyIteratorType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex._native._ProxyIterator",
    .tp_basicsize = sizeof(ProxyObject),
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
    ProxyObject *iterator = (ProxyObject *)ProxyIteratorType.tp_alloc(&ProxyIteratorType, 0);
    if (iterator == NULL) {
        Py_DECREF(source);
        return NULL;
    }
    iterator->wrapped = source;
    return (PyObject *)iterator;
}

static PyObject *
proxy_iter(ProxyObject *proxy)
{
    return proxy_wrap_iterator(PyObject_GetIter(proxy->wrapped));
}

static PyObject *
sequenceproxy_reversed(ProxyObject *proxy, PyObject *ignored)
{
    return proxy_wrap_iterator(PyObject_CallOneArg((PyObject *)&PyReversed_Type, proxy->wrapped));
}

static Py_ssize_t
proxy_len(ProxyObject *proxy)
{
    return PyObject_Length(proxy->wrapped);
}

static int
proxy_contains(ProxyObject *proxy, PyObject *value)
{
    return PySequence_Contains(proxy->wrapped, value);
}

static PyObject *
proxy_repr(ProxyObject *proxy)
{
    int entered = Py_ReprEnter((PyObject *)proxy);
    if (entered < 0) {
        return NULL;
    }
    if (entered > 0) {
        return PyUnicode_FromString("...");
    }
    PyObject *name = PyType_GetName(Py_TYPE(proxy));
    PyObject *result = name == NULL ? NULL : PyUnicode_FromFormat("%U(%R)", name, proxy->wrapped);
    Py_XDECREF(name);
    Py_ReprLeave((PyObject *)proxy);
    return result;
}

static PyObject *
sequenceproxy_get(ProxyObject *proxy, PyObject *index)
{
    return PyObject_GetItem(proxy->wrapped, index);
}

static PyObject *
sequenceproxy_item(ProxyObject *proxy, Py_ssize_t index)
{
    return PySequence_GetItem(proxy->wrapped, index);
}

static PyObject *
sequenceproxy_count(ProxyObject *proxy, PyObject *value)
{
    PyObject *method;
    int found = PyObject_GetOptionalAttrString(proxy->wrapped, "count", &method);
    if (found < 0) {
        return NULL;
    }
    if (found) {
        PyObject *result = PyObject_CallOneArg(method, value);
        Py_DECREF(method);
        return result;
    }
    Py_ssize_t result = PySequence_Count(proxy->wrapped, value);
    return result < 0 ? NULL : PyLong_FromSsize_t(result);
}

static PyObject *
sequenceproxy_index(ProxyObject *proxy, PyObject *args)
{
    PyObject *value, *start_arg = NULL, *stop_arg = NULL;
    if (!PyArg_UnpackTuple(args, "index", 1, 3, &value, &start_arg, &stop_arg)) {
        return NULL;
    }
    PyObject *method;
    int found = PyObject_GetOptionalAttrString(proxy->wrapped, "index", &method);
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
        Py_ssize_t length = PyObject_Length(proxy->wrapped);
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
        PyObject *item = PySequence_GetItem(proxy->wrapped, i);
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
setproxy_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *source = proxy_argument(type, args, kwargs);
    if (source == NULL) {
        return NULL;
    }
    if (Py_IS_TYPE(source, &SetProxyType)) {
        source = ((ProxyObject *)source)->wrapped;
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
setproxy_operand(PyObject *object)
{
    return Py_IS_TYPE(object, &SetProxyType) ? ((ProxyObject *)object)->wrapped : object;
}

/* Like mappingproxy's union, dispatch the operation on the wrapped objects.
   In-place slots are deliberately absent. */
static PyObject *
setproxy_union(PyObject *left, PyObject *right)
{
    return PyNumber_Or(setproxy_operand(left), setproxy_operand(right));
}

static PyObject *
setproxy_intersection(PyObject *left, PyObject *right)
{
    return PyNumber_And(setproxy_operand(left), setproxy_operand(right));
}

static PyObject *
setproxy_difference(PyObject *left, PyObject *right)
{
    return PyNumber_Subtract(setproxy_operand(left), setproxy_operand(right));
}

static PyObject *
setproxy_symmetric_difference(PyObject *left, PyObject *right)
{
    return PyNumber_Xor(setproxy_operand(left), setproxy_operand(right));
}

static PyObject *
setproxy_richcompare(PyObject *left, PyObject *right, int op)
{
    return PyObject_RichCompare(setproxy_operand(left), setproxy_operand(right), op);
}

static PyMethodDef sequenceproxy_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__reversed__", (PyCFunction)sequenceproxy_reversed, METH_NOARGS, NULL},
    {"count", (PyCFunction)sequenceproxy_count, METH_O, NULL},
    {"index", (PyCFunction)sequenceproxy_index, METH_VARARGS, NULL},
    {NULL},
};

static PyMethodDef setproxy_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {NULL},
};

static PyMappingMethods sequenceproxy_mapping = {
    .mp_length = (lenfunc)proxy_len,
    .mp_subscript = (binaryfunc)sequenceproxy_get,
};

static PySequenceMethods sequenceproxy_slots = {
    .sq_length = (lenfunc)proxy_len,
    .sq_item = (ssizeargfunc)sequenceproxy_item,
    .sq_contains = (objobjproc)proxy_contains,
};

static PySequenceMethods setproxy_sequence = {
    .sq_length = (lenfunc)proxy_len,
    .sq_contains = (objobjproc)proxy_contains,
};

static PyNumberMethods setproxy_number = {
    .nb_subtract = setproxy_difference,
    .nb_and = setproxy_intersection,
    .nb_xor = setproxy_symmetric_difference,
    .nb_or = setproxy_union,
};

static PyTypeObject SequenceProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SequenceProxy",
    .tp_basicsize = sizeof(ProxyObject),
    .tp_dealloc = (destructor)proxy_dealloc,
    .tp_repr = (reprfunc)proxy_repr,
    .tp_as_sequence = &sequenceproxy_slots,
    .tp_as_mapping = &sequenceproxy_mapping,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_SEQUENCE,
    .tp_doc = "Live read-only view of a sequence.",
    .tp_traverse = (traverseproc)proxy_traverse,
    .tp_clear = (inquiry)proxy_clear,
    .tp_iter = (getiterfunc)proxy_iter,
    .tp_methods = sequenceproxy_methods,
    .tp_new = sequenceproxy_new,
};

static PyTypeObject SetProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SetProxy",
    .tp_basicsize = sizeof(ProxyObject),
    .tp_dealloc = (destructor)proxy_dealloc,
    .tp_repr = (reprfunc)proxy_repr,
    .tp_as_number = &setproxy_number,
    .tp_as_sequence = &setproxy_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_doc = "Live read-only view of a set.",
    .tp_traverse = (traverseproc)proxy_traverse,
    .tp_clear = (inquiry)proxy_clear,
    .tp_richcompare = setproxy_richcompare,
    .tp_iter = (getiterfunc)proxy_iter,
    .tp_methods = setproxy_methods,
    .tp_new = setproxy_new,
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
