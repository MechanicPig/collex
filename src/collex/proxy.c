#include <Python.h>
#include <string.h>

typedef struct {
    PyObject_HEAD
    PyObject *wrapped;
} ProxyObject;

typedef struct {
    PyObject *set_abc;
} proxy_state;

static struct PyModuleDef proxy_module;
static PyTypeObject SequenceProxyType;
static PyTypeObject SetProxyType;

static int
proxy_traverse(PyObject *self, visitproc visit, void *arg)
{
    ProxyObject *proxy = (ProxyObject *)self;
    Py_VISIT(proxy->wrapped);
    return 0;
}

static int
proxy_clear(PyObject *self)
{
    ProxyObject *proxy = (ProxyObject *)self;
    Py_CLEAR(proxy->wrapped);
    return 0;
}

static void
proxy_dealloc(PyObject *self)
{
    PyObject_GC_UnTrack(self);
    Py_TRASHCAN_BEGIN(self, proxy_dealloc)
    proxy_clear(self);
    Py_TYPE(self)->tp_free(self);
    Py_TRASHCAN_END
}

static PyObject *
proxy_parse_arg(const char *name, PyObject *args, PyObject *kwargs)
{
    if (kwargs != NULL && PyDict_GET_SIZE(kwargs) != 0) {
        return PyErr_Format(PyExc_TypeError, "%s() takes no keyword arguments", name);
    }
    Py_ssize_t nargs = PyTuple_GET_SIZE(args);
    if (nargs == 1) {
        return PyTuple_GET_ITEM(args, 0);
    }
    if (nargs == 0) {
        return PyErr_Format(PyExc_TypeError, "%s() missing required argument 'source' (pos 1)",
                            name);
    }
    return PyErr_Format(PyExc_TypeError, "%s() takes at most 1 argument (%zd given)", name, nargs);
}

static PyObject *
proxy_alloc(PyTypeObject *type, PyObject *source)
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
    PyObject *source = proxy_parse_arg("SequenceProxy", args, kwargs);
    if (source == NULL) {
        return NULL;
    }
    /* PySequence_Check excludes dict subclasses, but not frozendict subclasses. */
    if (!PySequence_Check(source) || PyFrozenDict_Check(source)) {
        return PyErr_Format(PyExc_TypeError, "SequenceProxy() argument must be a sequence, not %s",
                            Py_TYPE(source)->tp_name);
    }
    return proxy_alloc(type, source);
}

static PyObject *
proxy_iter(PyObject *self)
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PyObject_GetIter(proxy->wrapped);
}

static PyObject *
sequenceproxy_reversed(PyObject *self, PyObject *Py_UNUSED(ignored))
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PyObject_CallOneArg((PyObject *)&PyReversed_Type, proxy->wrapped);
}

static Py_ssize_t
proxy_len(PyObject *self)
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PyObject_Length(proxy->wrapped);
}

static int
proxy_contains(PyObject *self, PyObject *value)
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PySequence_Contains(proxy->wrapped, value);
}

static PyObject *
proxy_repr(PyObject *self)
{
    ProxyObject *proxy = (ProxyObject *)self;
    int entered = Py_ReprEnter(self);
    if (entered < 0) {
        return NULL;
    }
    if (entered > 0) {
        return PyUnicode_FromString("...");
    }
    const char *name = Py_TYPE(self)->tp_name;
    const char *separator = strrchr(name, '.');
    PyObject *result = PyUnicode_FromFormat("%s(%R)",
                                            separator == NULL ? name : separator + 1,
                                            proxy->wrapped);
    Py_ReprLeave(self);
    return result;
}

static PyObject *
sequenceproxy_getitem(PyObject *self, PyObject *index)
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PyObject_GetItem(proxy->wrapped, index);
}

static PyObject *
sequenceproxy_item(PyObject *self, Py_ssize_t index)
{
    ProxyObject *proxy = (ProxyObject *)self;
    PySequenceMethods *sequence = Py_TYPE(proxy->wrapped)->tp_as_sequence;
    if (sequence != NULL && sequence->sq_item != NULL) {
        /* The caller of this slot has already adjusted negative indices. */
        return sequence->sq_item(proxy->wrapped, index);
    }
    return PySequence_GetItem(proxy->wrapped, index);
}

static PyObject *
sequenceproxy_count(PyObject *self, PyObject *value)
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PyObject_CallMethod(proxy->wrapped, "count", "(O)", value);
}

static PyObject *
sequenceproxy_index(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    ProxyObject *proxy = (ProxyObject *)self;
    PyObject *method = PyObject_GetAttrString(proxy->wrapped, "index");
    if (method == NULL) {
        return NULL;
    }
    PyObject *result = PyObject_Vectorcall(method, args, (size_t)nargs, NULL);
    Py_DECREF(method);
    return result;
}

static PyObject *
proxy_unwrap(PyObject *object, PyTypeObject *type)
{
    return Py_IS_TYPE(object, type) ? ((ProxyObject *)object)->wrapped : object;
}

static PyObject *
proxy_binary_op(PyObject *left, PyObject *right, PyTypeObject *type, binaryfunc op)
{
    if (Py_EnterRecursiveCall(" in a proxy operation")) {
        return NULL;
    }
    PyObject *result = op(proxy_unwrap(left, type), proxy_unwrap(right, type));
    Py_LeaveRecursiveCall();
    return result;
}

static PyObject *
proxy_richcompare(PyObject *self, PyObject *other, int op)
{
    return PyObject_RichCompare(((ProxyObject *)self)->wrapped, other, op);
}

static Py_hash_t
sequenceproxy_hash(PyObject *self)
{
    if (Py_EnterRecursiveCall(" while hashing a proxy")) {
        return -1;
    }
    Py_hash_t hash = PyObject_Hash(((ProxyObject *)self)->wrapped);
    Py_LeaveRecursiveCall();
    return hash;
}

/* The numeric slots also handle reflected operations on native sequences. */
static PyObject *
sequenceproxy_add(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &SequenceProxyType, PyNumber_Add);
}

static PyObject *
sequenceproxy_mul(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &SequenceProxyType, PyNumber_Multiply);
}

static PyObject *
sequenceproxy_iadd(PyObject *Py_UNUSED(self), PyObject *Py_UNUSED(other))
{
    PyErr_SetString(PyExc_TypeError, "'+=' is not supported by SequenceProxy; use '+' instead");
    return NULL;
}

static PyObject *
sequenceproxy_imul(PyObject *Py_UNUSED(self), PyObject *Py_UNUSED(other))
{
    PyErr_SetString(PyExc_TypeError, "'*=' is not supported by SequenceProxy; use '*' instead");
    return NULL;
}

static PyObject *
setproxy_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *source = proxy_parse_arg("SetProxy", args, kwargs);
    if (source == NULL) {
        return NULL;
    }
    PySequenceMethods *sequence = Py_TYPE(source)->tp_as_sequence;
    if (PyAnySet_Check(source) ||
        (sequence != NULL && sequence->sq_contains != NULL &&
         (PySequence_Check(source) || PyMapping_Check(source)))) {
        return proxy_alloc(type, source);
    }

    /* Registered sets can provide membership without subscripting. */
    PyObject *module = PyState_FindModule(&proxy_module);
    proxy_state *state = module == NULL ? NULL : PyModule_GetState(module);
    if (state == NULL || state->set_abc == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "SetProxy module state is unavailable");
        return NULL;
    }
    int is_set = PyObject_IsInstance(source, state->set_abc);
    if (is_set < 0) {
        return NULL;
    }
    if (is_set == 0) {
        return PyErr_Format(PyExc_TypeError,
                            "SetProxy() argument must be a set or a subscriptable container "
                            "with membership, not %s", Py_TYPE(source)->tp_name);
    }
    return proxy_alloc(type, source);
}

static PyObject *
setproxy_isdisjoint(PyObject *self, PyObject *other)
{
    ProxyObject *proxy = (ProxyObject *)self;
    return PyObject_CallMethod(proxy->wrapped, "isdisjoint", "(O)",
                               proxy_unwrap(other, &SetProxyType));
}

/* Like mappingproxy's union, dispatch the operation on the wrapped objects. */
static PyObject *
setproxy_or(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &SetProxyType, PyNumber_Or);
}

static PyObject *
setproxy_and(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &SetProxyType, PyNumber_And);
}

static PyObject *
setproxy_sub(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &SetProxyType, PyNumber_Subtract);
}

static PyObject *
setproxy_xor(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &SetProxyType, PyNumber_Xor);
}

static PyObject *
setproxy_ior(PyObject *Py_UNUSED(self), PyObject *Py_UNUSED(other))
{
    PyErr_SetString(PyExc_TypeError, "'|=' is not supported by SetProxy; use '|' instead");
    return NULL;
}

static PyObject *
setproxy_iand(PyObject *Py_UNUSED(self), PyObject *Py_UNUSED(other))
{
    PyErr_SetString(PyExc_TypeError, "'&=' is not supported by SetProxy; use '&' instead");
    return NULL;
}

static PyObject *
setproxy_isub(PyObject *Py_UNUSED(self), PyObject *Py_UNUSED(other))
{
    PyErr_SetString(PyExc_TypeError, "'-=' is not supported by SetProxy; use '-' instead");
    return NULL;
}

static PyObject *
setproxy_ixor(PyObject *Py_UNUSED(self), PyObject *Py_UNUSED(other))
{
    PyErr_SetString(PyExc_TypeError, "'^=' is not supported by SetProxy; use '^' instead");
    return NULL;
}

static PyMethodDef sequenceproxy_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"__reversed__", sequenceproxy_reversed, METH_NOARGS, NULL},
    {"count", sequenceproxy_count, METH_O, NULL},
    {"index", (PyCFunction)(void(*)(void))sequenceproxy_index, METH_FASTCALL, NULL},
    {NULL},
};

static PyMethodDef setproxy_methods[] = {
    {"__class_getitem__", Py_GenericAlias, METH_O | METH_CLASS, NULL},
    {"isdisjoint", setproxy_isdisjoint, METH_O, NULL},
    {NULL},
};

static PyMappingMethods sequenceproxy_as_mapping = {
    .mp_length = proxy_len,
    .mp_subscript = sequenceproxy_getitem,
};

static PySequenceMethods sequenceproxy_as_sequence = {
    .sq_length = proxy_len,
    .sq_item = sequenceproxy_item,
    .sq_contains = proxy_contains,
};

static PyNumberMethods sequenceproxy_as_number = {
    .nb_add = sequenceproxy_add,
    .nb_multiply = sequenceproxy_mul,
    .nb_inplace_add = sequenceproxy_iadd,
    .nb_inplace_multiply = sequenceproxy_imul,
};

static PySequenceMethods setproxy_as_sequence = {
    .sq_length = proxy_len,
    .sq_contains = proxy_contains,
};

static PyNumberMethods setproxy_as_number = {
    .nb_subtract = setproxy_sub,
    .nb_and = setproxy_and,
    .nb_xor = setproxy_xor,
    .nb_or = setproxy_or,
    .nb_inplace_subtract = setproxy_isub,
    .nb_inplace_and = setproxy_iand,
    .nb_inplace_xor = setproxy_ixor,
    .nb_inplace_or = setproxy_ior,
};

static PyTypeObject SequenceProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SequenceProxy",
    .tp_basicsize = sizeof(ProxyObject),
    .tp_dealloc = proxy_dealloc,
    .tp_repr = proxy_repr,
    .tp_as_number = &sequenceproxy_as_number,
    .tp_as_sequence = &sequenceproxy_as_sequence,
    .tp_as_mapping = &sequenceproxy_as_mapping,
    .tp_hash = sequenceproxy_hash,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_SEQUENCE,
    .tp_doc = "Live read-only view of a sequence.",
    .tp_traverse = proxy_traverse,
    .tp_clear = proxy_clear,
    .tp_richcompare = proxy_richcompare,
    .tp_iter = proxy_iter,
    .tp_methods = sequenceproxy_methods,
    .tp_new = sequenceproxy_new,
};

static PyTypeObject SetProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SetProxy",
    .tp_basicsize = sizeof(ProxyObject),
    .tp_dealloc = proxy_dealloc,
    .tp_repr = proxy_repr,
    .tp_as_number = &setproxy_as_number,
    .tp_as_sequence = &setproxy_as_sequence,
    .tp_hash = PyObject_HashNotImplemented,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_doc = "Live read-only view of a set.",
    .tp_traverse = proxy_traverse,
    .tp_clear = proxy_clear,
    .tp_richcompare = proxy_richcompare,
    .tp_iter = proxy_iter,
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
        PyModule_AddType(module, &SequenceProxyType) < 0 ||
        PyModule_AddType(module, &SetProxyType) < 0) {
        Py_CLEAR(module);
    }
    return module;
}
