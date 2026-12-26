#include <Python.h>
#include <string.h>

typedef struct {
    PyObject_HEAD
    PyObject *wrapped;
} ProxyObject;

typedef struct {
    PyObject *count;
    PyObject *index;
    PyObject *isdisjoint;
} proxy_state;

static char sequenceproxy_token;
static char setproxy_token;

static proxy_state *
proxy_get_state(PyObject *self)
{
    return PyType_GetModuleState(Py_TYPE(self));
}

static int
proxy_traverse(PyObject *self, visitproc visit, void *arg)
{
    Py_VISIT(Py_TYPE(self));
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
    PyTypeObject *type = Py_TYPE(self);
    PyObject_GC_UnTrack(self);
    Py_TRASHCAN_BEGIN(self, proxy_dealloc)
    proxy_clear(self);
    type->tp_free(self);
    Py_DECREF(type);
    Py_TRASHCAN_END
}

static PyObject *
proxy_parse_arg(PyObject *const *args, Py_ssize_t nargs, PyObject *kwargs,
                PyObject *kwnames, const char *name, const char *keyword)
{
    Py_ssize_t nkwargs = kwargs != NULL ? PyDict_GET_SIZE(kwargs) :
                         kwnames != NULL ? PyTuple_GET_SIZE(kwnames) : 0;
    if (nargs == 1 && nkwargs == 0) {
        return Py_NewRef(args[0]);
    }
    if (nargs > 1 || nkwargs > 1 || (nargs && nkwargs)) {
        return PyErr_Format(PyExc_TypeError, "%s() takes at most 1 %sargument (%zd given)",
                            name, nargs == 0 ? "keyword " : "", nargs + nkwargs);
    }
    if (kwargs != NULL) {
        PyObject *value;
        if (PyDict_GetItemStringRef(kwargs, keyword, &value) != 0) {
            return value;
        }
    }
    else if (nkwargs != 0) {
        PyObject *key = PyTuple_GET_ITEM(kwnames, 0);
        if (PyUnicode_CompareWithASCIIString(key, keyword) == 0) {
            return Py_NewRef(args[nargs]);
        }
    }
    return PyErr_Format(PyExc_TypeError, "%s() missing required argument '%s' (pos 1)",
                        name, keyword);
}

static PyObject *
proxy_alloc(PyTypeObject *type, PyObject *object)
{
    ProxyObject *proxy = (ProxyObject *)type->tp_alloc(type, 0);
    if (proxy != NULL) {
        proxy->wrapped = Py_NewRef(object);
    }
    return (PyObject *)proxy;
}

static PyObject *
sequenceproxy_new_impl(PyTypeObject *type, PyObject *sequence)
{
    int is_sequence = PySequence_Check(sequence);
#if PY_VERSION_HEX >= 0x030f0000
    /* PySequence_Check excludes dict subclasses, but not frozendict subclasses. */
    is_sequence = is_sequence && !PyFrozenDict_Check(sequence);
#endif
    if (!is_sequence) {
        return PyErr_Format(PyExc_TypeError, "SequenceProxy() argument must be a sequence, not %s",
                            Py_TYPE(sequence)->tp_name);
    }
    return proxy_alloc(type, sequence);
}

static PyObject *
sequenceproxy_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *sequence = proxy_parse_arg(_PyTuple_CAST(args)->ob_item, PyTuple_GET_SIZE(args),
                                        kwargs, NULL, "SequenceProxy", "sequence");
    if (sequence == NULL) {
        return NULL;
    }
    PyObject *result = sequenceproxy_new_impl(type, sequence);
    Py_DECREF(sequence);
    return result;
}

static PyObject *
sequenceproxy_vectorcall(PyObject *type, PyObject *const *args, size_t nargsf, PyObject *kwnames)
{
    PyObject *sequence = proxy_parse_arg(args, PyVectorcall_NARGS(nargsf), NULL, kwnames,
                                        "SequenceProxy", "sequence");
    if (sequence == NULL) {
        return NULL;
    }
    PyObject *result = sequenceproxy_new_impl((PyTypeObject *)type, sequence);
    Py_DECREF(sequence);
    return result;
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
    proxy_state *state = proxy_get_state(self);
    if (state == NULL) {
        return NULL;
    }
    return PyObject_CallMethodOneArg(proxy->wrapped, state->count, value);
}

static PyObject *
sequenceproxy_index(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    ProxyObject *proxy = (ProxyObject *)self;
    proxy_state *state = proxy_get_state(self);
    if (state == NULL) {
        return NULL;
    }
    PyObject *stack[4] = {proxy->wrapped};
    if (nargs <= 3) {
        for (Py_ssize_t i = 0; i < nargs; i++) {
            stack[i + 1] = args[i];
        }
        return PyObject_VectorcallMethod(state->index, stack,
                                         (size_t)(nargs + 1) | PY_VECTORCALL_ARGUMENTS_OFFSET,
                                         NULL);
    }

    /* A custom index() may accept more than the usual three arguments. */
    PyObject *method = PyObject_GetAttr(proxy->wrapped, state->index);
    if (method == NULL) {
        return NULL;
    }
    PyObject *result = PyObject_Vectorcall(method, args, (size_t)nargs, NULL);
    Py_DECREF(method);
    return result;
}

static PyObject *
proxy_unwrap(PyObject *object, void *token)
{
    return PyType_GetSlot(Py_TYPE(object), Py_tp_token) == token ? ((ProxyObject *)object)->wrapped : object;
}

static PyObject *
proxy_binary_op(PyObject *left, PyObject *right, void *token, binaryfunc op)
{
    if (Py_EnterRecursiveCall(" in a proxy operation")) {
        return NULL;
    }
    PyObject *result = op(proxy_unwrap(left, token), proxy_unwrap(right, token));
    Py_LeaveRecursiveCall();
    return result;
}

static PyObject *
proxy_richcompare(PyObject *self, PyObject *other, int op)
{
    return PyObject_RichCompare(((ProxyObject *)self)->wrapped, other, op);
}

static PyObject *
proxy_str(PyObject *self)
{
    return PyObject_Str(((ProxyObject *)self)->wrapped);
}

static Py_hash_t
proxy_hash(PyObject *self)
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
    return proxy_binary_op(left, right, &sequenceproxy_token, PyNumber_Add);
}

static PyObject *
sequenceproxy_mul(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &sequenceproxy_token, PyNumber_Multiply);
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
setproxy_new_impl(PyTypeObject *type, PyObject *set)
{
    PySequenceMethods *sequence = Py_TYPE(set)->tp_as_sequence;
    if (sequence == NULL || sequence->sq_contains == NULL) {
        return PyErr_Format(PyExc_TypeError, "SetProxy() argument must be a set, not %s",
                            Py_TYPE(set)->tp_name);
    }
    return proxy_alloc(type, set);
}

static PyObject *
setproxy_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *set = proxy_parse_arg(_PyTuple_CAST(args)->ob_item, PyTuple_GET_SIZE(args),
                                   kwargs, NULL, "SetProxy", "set");
    if (set == NULL) {
        return NULL;
    }
    PyObject *result = setproxy_new_impl(type, set);
    Py_DECREF(set);
    return result;
}

static PyObject *
setproxy_vectorcall(PyObject *type, PyObject *const *args, size_t nargsf, PyObject *kwnames)
{
    PyObject *set = proxy_parse_arg(args, PyVectorcall_NARGS(nargsf), NULL, kwnames,
                                   "SetProxy", "set");
    if (set == NULL) {
        return NULL;
    }
    PyObject *result = setproxy_new_impl((PyTypeObject *)type, set);
    Py_DECREF(set);
    return result;
}

static PyObject *
setproxy_isdisjoint(PyObject *self, PyObject *other)
{
    ProxyObject *proxy = (ProxyObject *)self;
    proxy_state *state = proxy_get_state(self);
    if (state == NULL) {
        return NULL;
    }
    return PyObject_CallMethodOneArg(proxy->wrapped, state->isdisjoint,
                                     proxy_unwrap(other, &setproxy_token));
}

/* Like mappingproxy's union, dispatch the operation on the wrapped objects. */
static PyObject *
setproxy_or(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &setproxy_token, PyNumber_Or);
}

static PyObject *
setproxy_and(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &setproxy_token, PyNumber_And);
}

static PyObject *
setproxy_sub(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &setproxy_token, PyNumber_Subtract);
}

static PyObject *
setproxy_xor(PyObject *left, PyObject *right)
{
    return proxy_binary_op(left, right, &setproxy_token, PyNumber_Xor);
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

static PyType_Slot SequenceProxyType_slots[] = {
    {Py_tp_dealloc, (void *)proxy_dealloc},
    {Py_tp_repr, (void *)proxy_repr},
    {Py_nb_add, (void *)sequenceproxy_add},
    {Py_nb_multiply, (void *)sequenceproxy_mul},
    {Py_nb_inplace_add, (void *)sequenceproxy_iadd},
    {Py_nb_inplace_multiply, (void *)sequenceproxy_imul},
    {Py_sq_length, (void *)proxy_len},
    {Py_sq_item, (void *)sequenceproxy_item},
    {Py_sq_contains, (void *)proxy_contains},
    {Py_mp_length, (void *)proxy_len},
    {Py_mp_subscript, (void *)sequenceproxy_getitem},
    {Py_tp_str, (void *)proxy_str},
    {Py_tp_hash, (void *)proxy_hash},
    {Py_tp_doc, (void *)"SequenceProxy(sequence)\n--\n\nLive read-only view of a sequence."},
    {Py_tp_traverse, (void *)proxy_traverse},
    {Py_tp_clear, (void *)proxy_clear},
    {Py_tp_richcompare, (void *)proxy_richcompare},
    {Py_tp_iter, (void *)proxy_iter},
    {Py_tp_methods, (void *)sequenceproxy_methods},
    {Py_tp_new, (void *)sequenceproxy_new},
    {Py_tp_vectorcall, (void *)sequenceproxy_vectorcall},
    {Py_tp_token, (void *)&sequenceproxy_token},
    {0, NULL},
};

static PyType_Spec SequenceProxyType_spec = {
    .name = "collex.SequenceProxy",
    .basicsize = sizeof(ProxyObject),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_SEQUENCE | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = SequenceProxyType_slots,
};

static PyType_Slot SetProxyType_slots[] = {
    {Py_tp_dealloc, (void *)proxy_dealloc},
    {Py_tp_repr, (void *)proxy_repr},
    {Py_nb_subtract, (void *)setproxy_sub},
    {Py_nb_and, (void *)setproxy_and},
    {Py_nb_xor, (void *)setproxy_xor},
    {Py_nb_or, (void *)setproxy_or},
    {Py_nb_inplace_subtract, (void *)setproxy_isub},
    {Py_nb_inplace_and, (void *)setproxy_iand},
    {Py_nb_inplace_xor, (void *)setproxy_ixor},
    {Py_nb_inplace_or, (void *)setproxy_ior},
    {Py_sq_length, (void *)proxy_len},
    {Py_sq_contains, (void *)proxy_contains},
    {Py_tp_str, (void *)proxy_str},
    {Py_tp_hash, (void *)proxy_hash},
    {Py_tp_doc, (void *)"SetProxy(set)\n--\n\nLive read-only view of a set."},
    {Py_tp_traverse, (void *)proxy_traverse},
    {Py_tp_clear, (void *)proxy_clear},
    {Py_tp_richcompare, (void *)proxy_richcompare},
    {Py_tp_iter, (void *)proxy_iter},
    {Py_tp_methods, (void *)setproxy_methods},
    {Py_tp_new, (void *)setproxy_new},
    {Py_tp_vectorcall, (void *)setproxy_vectorcall},
    {Py_tp_token, (void *)&setproxy_token},
    {0, NULL},
};

static PyType_Spec SetProxyType_spec = {
    .name = "collex.SetProxy",
    .basicsize = sizeof(ProxyObject),
    .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_IMMUTABLETYPE,
    .slots = SetProxyType_slots,
};

static int
proxy_module_traverse(PyObject *module, visitproc visit, void *arg)
{
    proxy_state *state = PyModule_GetState(module);
    Py_VISIT(state->count);
    Py_VISIT(state->index);
    Py_VISIT(state->isdisjoint);
    return 0;
}

static int
proxy_module_clear(PyObject *module)
{
    proxy_state *state = PyModule_GetState(module);
    Py_CLEAR(state->count);
    Py_CLEAR(state->index);
    Py_CLEAR(state->isdisjoint);
    return 0;
}

static void
proxy_module_free(void *module)
{
    proxy_module_clear(module);
}

static int
proxy_module_exec(PyObject *module)
{
    proxy_state *state = PyModule_GetState(module);
    if ((state->count = PyUnicode_InternFromString("count")) == NULL ||
        (state->index = PyUnicode_InternFromString("index")) == NULL ||
        (state->isdisjoint = PyUnicode_InternFromString("isdisjoint")) == NULL) {
        return -1;
    }
    PyType_Spec *specs[] = {&SequenceProxyType_spec, &SetProxyType_spec};
    for (size_t i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        PyObject *type = PyType_FromModuleAndSpec(module, specs[i], NULL);
        if (type == NULL) {
            return -1;
        }
        int status = PyModule_AddType(module, (PyTypeObject *)type);
        Py_DECREF(type);
        if (status < 0) {
            return -1;
        }
    }
    return 0;
}

static PyModuleDef_Slot proxy_module_slots[] = {
    {Py_mod_exec, proxy_module_exec},
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL},
};

static struct PyModuleDef proxy_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_proxy",
    .m_size = sizeof(proxy_state),
    .m_slots = proxy_module_slots,
    .m_traverse = proxy_module_traverse,
    .m_clear = proxy_module_clear,
    .m_free = proxy_module_free,
};

PyMODINIT_FUNC
PyInit__proxy(void)
{
    return PyModuleDef_Init(&proxy_module);
}
