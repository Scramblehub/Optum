// The runtimes' offsets the calls layer reads (bpf/calls.bpf.c), filled by its loader (calls.cpp);
// shared by both sides, so the layout can't drift.
#pragma once

struct calls_config {
  // CPython 3.12: PyThreadState, _PyCFrame, _PyInterpreterFrame, PyCodeObject, str, object, type.
  unsigned int py_tstate_cframe, py_cframe_current;
  unsigned int py_frame_code, py_frame_prev_instr, py_frame_localsplus;
  unsigned int py_code_flags, py_code_firstlineno, py_code_name, py_code_filename, py_code_qualname, py_code_adaptive;
  unsigned int py_unicode_length, py_unicode_data, py_object_type;
  unsigned int py_type_name, py_type_flags, py_heaptype_qualname;
};

// One Node build's V8 offsets (its own v8dbg_* metadata): calls_js_builds[i], i the uprobe's cookie.
#define CALLS_JS_BUILDS 8
struct calls_js_build {
  int fp_function, fp_context, shared, function_data, tag, pad;
};
