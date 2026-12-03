#include <Python.h>
#include <string.h>

#define Py_BUILD_CORE
#include "internal/pycore_modsupport.h"
#undef Py_BUILD_CORE

typedef struct {
    PyObject_HEAD
    PyObject *wrapped;
} ProxyObject;

typedef struct {
    PyObject *count;
    PyObject *index;
    PyObject *isdisjoint;
} proxy_state;

static struct PyModuleDef proxy_module;
static PyTypeObject SequenceProxyType;
static PyTypeObject SetProxyType;

static proxy_state *
proxy_get_state(void)
{
    PyObject *module = PyState_FindModule(&proxy_module);
    if (module == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "proxy module state is unavailable");
        return NULL;
    }
    return PyModule_GetState(module);
}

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
proxy_parse_arg(PyObject *const *args, Py_ssize_t nargs, PyObject *kwargs,
                PyObject *kwnames, _PyArg_Parser *parser)
{
    PyObject *buffer[1];
    PyObject *const *parsed = _PyArg_UnpackKeywords(
        args, nargs, kwargs, kwnames, parser, 1, 1, 0, 0, buffer);
    return parsed == NULL ? NULL : parsed[0];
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

static const char *const sequenceproxy_keywords[] = {"sequence", NULL};
static _PyArg_Parser sequenceproxy_parser = {
    .keywords = sequenceproxy_keywords,
    .fname = "SequenceProxy",
};

static PyObject *
sequenceproxy_new_impl(PyTypeObject *type, PyObject *sequence)
{
    /* PySequence_Check excludes dict subclasses, but not frozendict subclasses. */
    if (!PySequence_Check(sequence) || PyFrozenDict_Check(sequence)) {
        return PyErr_Format(PyExc_TypeError, "SequenceProxy() argument must be a sequence, not %s",
                            Py_TYPE(sequence)->tp_name);
    }
    return proxy_alloc(type, sequence);
}

static PyObject *
sequenceproxy_new(PyTypeObject *type, PyObject *args, PyObject *kwargs)
{
    PyObject *sequence = proxy_parse_arg(_PyTuple_CAST(args)->ob_item, PyTuple_GET_SIZE(args),
                                        kwargs, NULL, &sequenceproxy_parser);
    return sequence == NULL ? NULL : sequenceproxy_new_impl(type, sequence);
}

static PyObject *
sequenceproxy_vectorcall(PyObject *type, PyObject *const *args, size_t nargsf, PyObject *kwnames)
{
    PyObject *sequence = proxy_parse_arg(args, PyVectorcall_NARGS(nargsf), NULL, kwnames,
                                        &sequenceproxy_parser);
    return sequence == NULL ? NULL : sequenceproxy_new_impl((PyTypeObject *)type, sequence);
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
    proxy_state *state = proxy_get_state();
    if (state == NULL) {
        return NULL;
    }
    return PyObject_CallMethodOneArg(proxy->wrapped, state->count, value);
}

static PyObject *
sequenceproxy_index(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    ProxyObject *proxy = (ProxyObject *)self;
    proxy_state *state = proxy_get_state();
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

static const char *const setproxy_keywords[] = {"set", NULL};
static _PyArg_Parser setproxy_parser = {
    .keywords = setproxy_keywords,
    .fname = "SetProxy",
};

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
                                   kwargs, NULL, &setproxy_parser);
    return set == NULL ? NULL : setproxy_new_impl(type, set);
}

static PyObject *
setproxy_vectorcall(PyObject *type, PyObject *const *args, size_t nargsf, PyObject *kwnames)
{
    PyObject *set = proxy_parse_arg(args, PyVectorcall_NARGS(nargsf), NULL, kwnames,
                                   &setproxy_parser);
    return set == NULL ? NULL : setproxy_new_impl((PyTypeObject *)type, set);
}

static PyObject *
setproxy_isdisjoint(PyObject *self, PyObject *other)
{
    ProxyObject *proxy = (ProxyObject *)self;
    proxy_state *state = proxy_get_state();
    if (state == NULL) {
        return NULL;
    }
    return PyObject_CallMethodOneArg(proxy->wrapped, state->isdisjoint,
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
    .tp_str = proxy_str,
    .tp_hash = proxy_hash,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_SEQUENCE,
    .tp_doc = "SequenceProxy(sequence)\n--\n\nLive read-only view of a sequence.",
    .tp_traverse = proxy_traverse,
    .tp_clear = proxy_clear,
    .tp_richcompare = proxy_richcompare,
    .tp_iter = proxy_iter,
    .tp_methods = sequenceproxy_methods,
    .tp_new = sequenceproxy_new,
    .tp_vectorcall = sequenceproxy_vectorcall,
};

static PyTypeObject SetProxyType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "collex.SetProxy",
    .tp_basicsize = sizeof(ProxyObject),
    .tp_dealloc = proxy_dealloc,
    .tp_repr = proxy_repr,
    .tp_as_number = &setproxy_as_number,
    .tp_as_sequence = &setproxy_as_sequence,
    .tp_str = proxy_str,
    .tp_hash = proxy_hash,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC,
    .tp_doc = "SetProxy(set)\n--\n\nLive read-only view of a set.",
    .tp_traverse = proxy_traverse,
    .tp_clear = proxy_clear,
    .tp_richcompare = proxy_richcompare,
    .tp_iter = proxy_iter,
    .tp_methods = setproxy_methods,
    .tp_new = setproxy_new,
    .tp_vectorcall = setproxy_vectorcall,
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
    if ((state->count = PyUnicode_InternFromString("count")) == NULL ||
        (state->index = PyUnicode_InternFromString("index")) == NULL ||
        (state->isdisjoint = PyUnicode_InternFromString("isdisjoint")) == NULL ||
        PyModule_AddType(module, &SequenceProxyType) < 0 ||
        PyModule_AddType(module, &SetProxyType) < 0) {
        Py_CLEAR(module);
    }
    return module;
}
