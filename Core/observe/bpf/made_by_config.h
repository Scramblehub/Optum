// The runtimes' offsets the made-by programs read stacks with (bpf/made_by.bpf.c), filled by the
// loader (made_by.cpp) per runtime version; shared by both sides, so the layout can't drift.
#pragma once

struct config {
  unsigned int py_tstate_cframe, py_cframe_current, py_frame_code, py_frame_prev, py_frame_owner,
               py_code_qualname, py_code_filename, py_unicode_data, py_tstate_context,
               py_call_soon_context;  // asyncio: call_soon's `context` argument in its frame
};

// One Node build's V8 offsets (its own v8dbg_* metadata): js_builds[i], i the uprobes' cookie.
#define JS_BUILDS 8
struct js_build {
  int fp_function, fp_context, shared, function_data, tag, pad;
};

// One PHP build's offsets (Core/observe/lang/php/php_offsets.py: compiled against its own headers):
// php_builds[i], i the request-startup uprobe's cookie. Addresses relative to libphp's base.
#define PHP_BUILDS 8
struct php_build {
  unsigned long long request_startup, executor_globals;
  int eg_current_execute_data, ed_func, ed_prev, fn_type, user_function, fn_name, fn_scope, ce_name, str_val,
      fn_filename;
};
