# External libraries

Third-party code, pinned as shallow git submodules so every build uses the same versions.
After cloning: `git submodule update --init --depth 1`.

| Library | Version | License | Used for |
|---|---|---|---|
| [nlohmann/json](https://github.com/nlohmann/json) | v3.11.3 | MIT | Reading and writing the JSON graph format |
| [CLI11](https://github.com/CLIUtils/CLI11) | v2.4.2 | BSD-3-Clause | The `optum` command line |
| [Catch2](https://github.com/catchorg/Catch2) | v3.7.1 | BSL-1.0 | Tests |
| [tree-sitter](https://github.com/tree-sitter/tree-sitter) | v0.27.2 | MIT | Parsing runtime (ABI 13–15) |
| [tree-sitter-python](https://github.com/tree-sitter/tree-sitter-python) | v0.25.0 | MIT | Python grammar (ABI 15) |
| [tree-sitter-javascript](https://github.com/tree-sitter/tree-sitter-javascript) | v0.25.0 | MIT | JavaScript + JSX grammar (ABI 15) |
| [tree-sitter-typescript](https://github.com/tree-sitter/tree-sitter-typescript) | v0.23.2 | MIT | TypeScript and TSX grammars (ABI 14) |
| [tree-sitter-c](https://github.com/tree-sitter/tree-sitter-c) | v0.24.2 | MIT | C grammar (ABI 15) |
| [cpp-httplib](https://github.com/yhirose/cpp-httplib) | v0.67.0 | MIT | The HTTP server of `optum serve` (header-only) |
| [capstone](https://github.com/capstone-engine/capstone) | 5.0.9 | BSD-3-Clause | x86-64 disassembly for the binary frontend (built x86-only) |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (downloaded at configure time by CMake, not a submodule) | 3.6.8 (LTS) | Apache-2.0 | TLS for the app's https:// requests (an AI service the person chooses), through cpp-httplib. From the release's `mbedtls-3.6.8.tar.bz2`, SHA-256 `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b` as published with the release |
| [SQLite](https://www.sqlite.org/) (the amalgamation, committed in `sqlite/`, not a submodule) | 3.54.1 | public domain | Reading browser history files for `optum detect`. From `sqlite-amalgamation-3540100.zip`, SHA3-256 `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30` as published on sqlite.org |

**Binary corpus sources** (`corpus/`): compiled by `tests/tools/build_corpus.py` into test binaries,
never linked into Optum.

| Project | Version | License | Used for |
|---|---|---|---|
| [zlib](https://github.com/madler/zlib) | v1.3.1 | Zlib | `libz.so`, `minigzip`, `example` |
| [cJSON](https://github.com/DaveGamble/cJSON) | v1.7.18 | MIT | `libcjson.so`, `cjson_test` |
| [lz4](https://github.com/lz4/lz4) | v1.11.1 | BSD-2-Clause (lib/) | `liblz4.so`, `lz4_frame`, `lz4_file` (sealed test data) |
| [parson](https://github.com/kgabis/parson) | `ec53fb6` (no release tags) | MIT | `libparson.so`, `parson_tests` (sealed test data) |
| sqlite (optional, downloaded and SHA3-checked, not a submodule) | 3.54.1 | public domain | `libsqlite3.so`, local runs only |

From the system, not a submodule: OpenSSL's libcrypto (`libssl-dev`), for `optum serve`'s password
hashes and session tokens.

Planned: a SQL grammar, capstone (`exp/frontend-binary`).
A grammar's ABI version must be one the runtime supports; check `LANGUAGE_VERSION` in its `src/parser.c`.

To upgrade one: `git -C External_Libraries/<name> fetch --depth 1 origin tag <tag> && git -C External_Libraries/<name> checkout <tag>`, then update this table and commit.
