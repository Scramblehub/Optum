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

# cpp-httplib (header-only), with TLS from Mbed TLS so the app can reach https:// services (an AI service the
# person chooses). One target for everything that includes httplib.h: the TLS switch changes its classes, so
# every user must agree. Mbed TLS is the 3.6 LTS release, pinned by the hash Mbed TLS publishes, built static;
# certificates come from the system (Windows' store; Linux's CA bundle).
include(FetchContent)
FetchContent_Declare(mbedtls
  URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
  URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(mbedtls)
add_library(optum_httplib INTERFACE)
target_include_directories(optum_httplib SYSTEM INTERFACE ${PROJECT_SOURCE_DIR}/External_Libraries/cpp-httplib)
# No "Expect: 100-continue" on requests: some servers never answer it, and each request then waited a second.
target_compile_definitions(optum_httplib INTERFACE CPPHTTPLIB_MBEDTLS_SUPPORT CPPHTTPLIB_EXPECT_100_THRESHOLD=1073741824)
target_link_libraries(optum_httplib INTERFACE mbedtls mbedx509 mbedcrypto)
if(WIN32)
  target_link_libraries(optum_httplib INTERFACE crypt32 bcrypt)
endif()

# Optum Audit's app, alone: what optum-audit (the download) and optum app run. Portable: Linux and Windows.
add_library(optum_audit_lib STATIC
  ${CMAKE_CURRENT_BINARY_DIR}/app_assets.cpp
  src/app.cpp
  src/assistant.cpp
  src/dashboard.cpp
  src/plans.cpp
  src/detect.cpp
  src/discover.cpp
  src/locale.cpp
  src/audit_report.cpp
  src/activity_log.cpp
  src/path_template.cpp
  src/window.cpp
)
target_include_directories(optum_audit_lib PUBLIC include PRIVATE src)
find_package(Threads REQUIRED)
target_link_libraries(optum_audit_lib PUBLIC nlohmann_json::nlohmann_json PRIVATE optum_httplib optum_sqlite Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(optum_audit_lib PRIVATE ${OPTUM_WARNINGS})
set(OPTUM_AUDIT_VERSION 0.3.2)  # the download's own version, apart from the engine's; optum app reports it too
target_compile_definitions(optum_audit_lib PUBLIC OPTUM_AUDIT_VERSION="${OPTUM_AUDIT_VERSION}")
if(WIN32)
  target_compile_definitions(optum_audit_lib PRIVATE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(optum_audit_lib PRIVATE ws2_32 shell32 advapi32 ole32 shlwapi user32 version)
  # The window: webview (External_Libraries/webview) over Edge WebView2. Only Microsoft's WebView2 headers
  # come from outside, pinned by hash; the runtime is part of Windows 10 and 11 (no DLL is shipped).
  include(FetchContent)
  FetchContent_Declare(mswebview2
    URL https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.1150.38
    URL_HASH SHA256=921c004bd1764b585496b2eb3eec0a59a9a98e698246f1d9a3f1c08d1d84ebd5
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(mswebview2)
  target_include_directories(optum_audit_lib SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/External_Libraries/webview/core/include
                             ${PROJECT_SOURCE_DIR}/External_Libraries/webview/compatibility/mingw/include  # EventToken.h
                             ${mswebview2_SOURCE_DIR}/build/native/include)
endif()

add_executable(optum-audit cli/audit_main.cpp)
target_link_libraries(optum-audit PRIVATE optum_audit_lib)
target_compile_options(optum-audit PRIVATE ${OPTUM_WARNINGS})
if(WIN32)
  # A windowed program: no console behind the window (one is opened only if it falls back to the browser).
  target_link_options(optum-audit PRIVATE -static -static-libgcc -static-libstdc++ -mwindows)
elseif(OPTUM_AUDIT_ONLY)
  target_link_options(optum-audit PRIVATE -static-libgcc -static-libstdc++)
endif()
if(OPTUM_AUDIT_ONLY)
  return()
endif()

# The core library: everything except the command-line front door.
add_library(optum_core
  ${CMAKE_CURRENT_BINARY_DIR}/version.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/console_html.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/replay_runner.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/suite_html.cpp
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
# cpp-httplib for optum serve (optum_httplib, above); OpenSSL's libcrypto for its password hashes and tokens.
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)  # compressed debug sections (Go's)
target_link_libraries(optum_core PUBLIC nlohmann_json::nlohmann_json
                      PRIVATE ZLIB::ZLIB tree_sitter tree_sitter_python tree_sitter_javascript
                              tree_sitter_typescript tree_sitter_c capstone Threads::Threads OpenSSL::Crypto optum_sqlite optum_httplib
                      PUBLIC optum_audit_lib)
target_compile_options(optum_core PRIVATE ${OPTUM_WARNINGS})

add_executable(optum cli/main.cpp)
target_link_libraries(optum PRIVATE optum_core CLI11::CLI11)
target_compile_options(optum PRIVATE ${OPTUM_WARNINGS})
add_subdirectory(observe)
