set(OPTUM_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion)

configure_file(src/version.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/version.cpp @ONLY)

# The console page (Core/console/console.html), compiled into optum; re-read when it changes.
set(OPTUM_CONSOLE_TEMPLATE ${CMAKE_CURRENT_SOURCE_DIR}/console/console.html)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OPTUM_CONSOLE_TEMPLATE})
file(READ ${OPTUM_CONSOLE_TEMPLATE} OPTUM_CONSOLE_HTML)
configure_file(src/console_html.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/console_html.cpp @ONLY)
# The replay runner (Core/replay/python/replay_runner.py), compiled into optum the same way.
set(OPTUM_REPLAY_RUNNER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/replay/python/replay_runner.py)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OPTUM_REPLAY_RUNNER_SRC})
file(READ ${OPTUM_REPLAY_RUNNER_SRC} OPTUM_REPLAY_RUNNER)
configure_file(src/replay_runner.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/replay_runner.cpp @ONLY)
# The builder's suite page (Core/console/suite.html), compiled in the same way.
set(OPTUM_SUITE_TEMPLATE ${CMAKE_CURRENT_SOURCE_DIR}/console/suite.html)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OPTUM_SUITE_TEMPLATE})
file(READ ${OPTUM_SUITE_TEMPLATE} OPTUM_SUITE_HTML)
configure_file(src/suite_html.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/suite_html.cpp @ONLY)

# Optum Audit's app (Core/app/) and the vendor catalog, compiled in: the app is one file.
set(OPTUM_APP_FILES ${CMAKE_CURRENT_SOURCE_DIR}/app/index.html ${CMAKE_CURRENT_SOURCE_DIR}/app/app.css
    ${CMAKE_CURRENT_SOURCE_DIR}/app/app.js ${CMAKE_CURRENT_SOURCE_DIR}/catalog/vendors.json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OPTUM_APP_FILES})
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/app/index.html OPTUM_APP_HTML)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/app/app.css OPTUM_APP_CSS)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/app/app.js OPTUM_APP_JS)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/catalog/vendors.json OPTUM_CATALOG_JSON)
configure_file(src/app_assets.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/app_assets.cpp @ONLY)

# The core library: everything except the command-line front door.
add_library(optum_core
  ${CMAKE_CURRENT_BINARY_DIR}/version.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/console_html.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/replay_runner.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/suite_html.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/app_assets.cpp
  src/ir.cpp
  src/ir_json.cpp
  src/score.cpp
  src/verify.cpp
  src/infer.cpp
  src/model.cpp
  src/simplicity.cpp
  src/plan.cpp
  src/store.cpp
  src/generate.cpp
  src/replay.cpp
  src/cost.cpp
  src/proposal.cpp
  src/usage.cpp
  src/answers.cpp
  src/next.cpp
  src/person.cpp
  src/scorecard.cpp
  src/link.cpp
  src/made_by.cpp
  src/ledger.cpp
  src/discover.cpp
  src/activity_log.cpp
  src/app.cpp
  src/audit_report.cpp
  src/detect.cpp
  src/check_service.cpp
  src/request_check.cpp
  src/mcp.cpp
  src/gate.cpp
  src/structure.cpp
  src/access_plan.cpp
  src/monitors.cpp
  src/class_request.cpp
  src/feature_service.cpp
  src/provenance.cpp
  src/suite.cpp
  src/serve.cpp
  src/audit.cpp
  src/retention.cpp
  src/console.cpp
  src/diagnose.cpp
  src/clones.cpp
  src/entities.cpp
  src/sql.cpp
  src/http.cpp
  src/view.cpp
  src/export.cpp
  src/process.cpp
  src/frontend.cpp
  src/syntax_tree.cpp
  src/frontends/python/python_frontend.cpp
  src/frontends/js/js_frontend.cpp
  src/frontends/c/c_frontend.cpp
  src/frontends/c/pp_expr.cpp
  src/frontends/binary/binary_frontend.cpp
  src/elf.cpp
  src/dwarf.cpp
)
target_include_directories(optum_core PUBLIC include)
# cpp-httplib (header-only) for optum serve; OpenSSL's libcrypto for its password hashes and tokens.
target_include_directories(optum_core SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/External_Libraries/cpp-httplib)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)  # compressed debug sections (Go's)
target_link_libraries(optum_core PUBLIC nlohmann_json::nlohmann_json
                      PRIVATE ZLIB::ZLIB tree_sitter tree_sitter_python tree_sitter_javascript
                              tree_sitter_typescript tree_sitter_c capstone Threads::Threads OpenSSL::Crypto optum_sqlite)
target_compile_options(optum_core PRIVATE ${OPTUM_WARNINGS})

add_executable(optum cli/main.cpp)
target_link_libraries(optum PRIVATE optum_core CLI11::CLI11)
target_compile_options(optum PRIVATE ${OPTUM_WARNINGS})
add_subdirectory(observe)
