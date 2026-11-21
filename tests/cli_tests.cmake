# CLI behaviour that isn't about a graph's content: help text and error messages.
# Included from tests/CMakeLists.txt.
set(CLI_SAMPLE ${CMAKE_SOURCE_DIR}/tests/fixtures/programs/python/basic_calls)

add_test(NAME cli_help_has_examples COMMAND optum graph --help)
set_tests_properties(cli_help_has_examples PROPERTIES PASS_REGULAR_EXPRESSION "Examples:.*Edge kinds:")

# A bad --edges fails fast, names the valid kinds, and exits non-zero without a graph.
add_test(NAME cli_unknown_edge_kind
         COMMAND sh -c "$<TARGET_FILE:optum> graph ${CLI_SAMPLE} -q --edges bogus 2>&1; test $? -ne 0")
set_tests_properties(cli_unknown_edge_kind PROPERTIES
  PASS_REGULAR_EXPRESSION "unknown edge kind 'bogus'.*sends_to")

add_test(NAME cli_missing_graph_file COMMAND sh -c "$<TARGET_FILE:optum> export /no/such.json 2>&1; test $? -ne 0")
set_tests_properties(cli_missing_graph_file PROPERTIES PASS_REGULAR_EXPRESSION "no such file \\(make one with")

# A write that fails after the file opened (full disk) must be reported, with a non-zero exit.
if(EXISTS /dev/full)
  add_test(NAME cli_write_failure_reported
           COMMAND sh -c "$<TARGET_FILE:optum> graph ${CLI_SAMPLE} -q -o /dev/full 2>&1; test $? -eq 2")
  set_tests_properties(cli_write_failure_reported PROPERTIES PASS_REGULAR_EXPRESSION "error writing /dev/full")
endif()

# A directory where a graph (or a binary) is expected is an error message, not an abort.
add_test(NAME cli_check_directory_is_an_error
         COMMAND sh -c "$<TARGET_FILE:optum> check ${CMAKE_SOURCE_DIR}/tests 2>&1; test $? -eq 1")
set_tests_properties(cli_check_directory_is_an_error PROPERTIES PASS_REGULAR_EXPRESSION "is a directory, not a graph JSON file")
add_test(NAME cli_disasm_directory_is_an_error
         COMMAND sh -c "$<TARGET_FILE:optum> disasm ${CMAKE_SOURCE_DIR}/tests 2>&1; test $? -eq 1")
set_tests_properties(cli_disasm_directory_is_an_error PROPERTIES PASS_REGULAR_EXPRESSION "is a directory, not an ELF file")

# optum recordings: expire, delete with proof, verify-deleted, and a broken audit log refused.
set(REC_DIR ${CMAKE_CURRENT_BINARY_DIR}/cli_recordings)
add_test(NAME cli_recordings_roundtrip
         COMMAND sh -c "set -e; d=${REC_DIR}; rm -rf $d $d.audit; mkdir -p $d; \
printf '%s\\n' '{\"tool\":\"t\",\"started\":\"2020-01-01T00:00:00Z\"}' '{\"tool\":\"t\",\"started\":\"2999-01-01T00:00:00Z\"}' 'not json' > $d/t.jsonl; \
O=$<TARGET_FILE:optum>; \
$O recordings expire $d --keep-days 30 --audit $d.audit --dry-run | grep -q 'dry run'; test ! -e $d.audit; \
$O recordings expire $d --keep-days 30 --audit $d.audit | grep -q '1 records removed'; \
test $(wc -l < $d/t.jsonl) -eq 2; \
$O recordings verify-deleted $d --audit $d.audit | grep -q ': ok'; \
echo '{\"tool\":\"t\",\"started\":\"2020-01-01T00:00:00Z\"}' >> $d/t.jsonl; \
if $O recordings verify-deleted $d --audit $d.audit; then exit 1; fi; \
$O recordings delete $d --audit $d.audit --all | grep -q 'removed'; \
test $(wc -c < $d/t.jsonl) -eq 0; \
$O audit verify $d.audit | grep -q '2 entries'; \
sed -i 's/optum recordings/someone else/' $d.audit; \
if $O recordings delete $d --audit $d.audit --all; then exit 1; fi; \
if $O recordings delete $d --audit $d.audit; then exit 1; fi; \
echo done")
set_tests_properties(cli_recordings_roundtrip PROPERTIES PASS_REGULAR_EXPRESSION "done")
