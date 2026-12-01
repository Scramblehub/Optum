#!/usr/bin/env python3
"""The PHP layer's offsets for one PHP build, from that build's own headers and its libphp's symbols.

    sudo python3 Core/observe/lang/php/php_offsets.py /proc/<pid>/root      (a container's root; / for the host)

Compiles a tiny offsetof() program against ROOT/usr/local/include/php (the official images install
them; php-dev elsewhere), so the layouts are the build's own, whatever its version, and reads where
php_request_startup and executor_globals sit in ROOT's libphp (mod_php) from its dynamic symbols.
Prints JSON: the library's path, and each offset by name.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

PROG = r"""
#include <stddef.h>
#include <stdio.h>
#include "php.h"
#define O(name, expr) printf("\"%s\": %zu,\n", name, (size_t)(expr))
int main(void) {
  printf("{\n");
  O("eg_current_execute_data", offsetof(zend_executor_globals, current_execute_data));
  O("ed_func", offsetof(zend_execute_data, func));
  O("ed_prev", offsetof(zend_execute_data, prev_execute_data));
  O("ed_opline", offsetof(zend_execute_data, opline));
  O("op_lineno", offsetof(zend_op, lineno));
  O("fn_type", offsetof(zend_function, common.type));
  O("fn_name", offsetof(zend_function, common.function_name));
  O("fn_scope", offsetof(zend_function, common.scope));
  O("fn_filename", offsetof(zend_function, op_array.filename));
  O("fn_line_start", offsetof(zend_function, op_array.line_start));
  O("ce_name", offsetof(zend_class_entry, name));
  O("str_val", offsetof(zend_string, val));
  O("user_function", ZEND_USER_FUNCTION);
  printf("\"php_version\": \"%s\"\n}\n", PHP_VERSION);
  return 0;
}
"""

LIBS = ["usr/lib/apache2/modules/libphp.so", "usr/local/lib/libphp.so"]


def symbols(lib, names):
    out = subprocess.run(["readelf", "-Ws", "--dyn-syms", lib], capture_output=True, text=True, check=True).stdout
    found = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) >= 8 and f[7] in names:
            found[f[7]] = int(f[1], 16)
    return found


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else "/"
    inc = os.path.join(root, "usr/local/include/php")
    lib = next((os.path.join(root, p) for p in LIBS if os.path.exists(os.path.join(root, p))), None)
    if not os.path.isdir(inc) or not lib:
        sys.exit(f"php_offsets: no PHP headers ({inc}) or no libphp under {root}")
    with tempfile.TemporaryDirectory() as d:
        # The headers copied out: the compiler must not run against a container's files in place.
        shutil.copytree(inc, os.path.join(d, "php"))
        src = os.path.join(d, "o.c")
        open(src, "w").write(PROG)
        incs = [f"-I{os.path.join(d, 'php', s)}" for s in ("", "main", "Zend", "TSRM", "ext")]
        subprocess.run(["gcc", "-w", *incs, src, "-o", os.path.join(d, "o")], check=True)
        o = json.loads(subprocess.run([os.path.join(d, "o")], capture_output=True, text=True, check=True).stdout)
    s = symbols(lib, {"php_request_startup", "executor_globals"})
    if len(s) != 2:
        sys.exit(f"php_offsets: {lib} lacks php_request_startup or executor_globals")
    o.update(lib=lib, request_startup=s["php_request_startup"], executor_globals=s["executor_globals"])
    if not re.match(r"^\d+\.\d+", o["php_version"]):
        sys.exit("php_offsets: no PHP version in the headers")
    print(json.dumps(o))


if __name__ == "__main__":
    main()
