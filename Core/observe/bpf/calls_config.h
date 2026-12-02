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
