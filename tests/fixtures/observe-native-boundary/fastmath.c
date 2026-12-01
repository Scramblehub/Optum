// A C extension for the native-boundary fixture: Python calls into C (scale, apply), C calls C
// (scale -> scale_one), and C calls back into Python (apply calls the function it is given).
#define PY_SSIZE_T_CLEAN
#include <Python.h>

static double scale_one(double x, double f) { return x * f; }

static PyObject* scale(PyObject* self, PyObject* args) {
  PyObject* list;
  double f, sum = 0;
  if (!PyArg_ParseTuple(args, "Od", &list, &f)) return NULL;
  for (Py_ssize_t i = 0; i < PyList_Size(list); i++) sum += scale_one(PyFloat_AsDouble(PyList_GetItem(list, i)), f);
  return PyFloat_FromDouble(sum);
}

static PyObject* apply(PyObject* self, PyObject* args) {
  PyObject *fn, *x;
  if (!PyArg_ParseTuple(args, "OO", &fn, &x)) return NULL;
  return PyObject_CallOneArg(fn, x);
}

static PyMethodDef methods[] = {{"scale", scale, METH_VARARGS, ""}, {"apply", apply, METH_VARARGS, ""}, {NULL, NULL, 0, NULL}};
static struct PyModuleDef module = {PyModuleDef_HEAD_INIT, "fastmath", NULL, -1, methods};
PyMODINIT_FUNC PyInit_fastmath(void) { return PyModule_Create(&module); }
