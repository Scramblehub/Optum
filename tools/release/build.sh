#!/usr/bin/env bash
# Builds Optum Audit's downloads, each in a throwaway container (run in the lab VM: it needs Docker):
#   linux    optum-audit for x86-64 Linux, on manylinux_2_28 (glibc 2.28: Ubuntu 20.04+, Debian 10+), the C++
#            runtime linked in
#   windows  optum-audit.exe for x86-64 Windows, cross-built with MinGW-w64, fully static (no DLLs)
# Then each is smoke-tested (tools/release/smoke.py; the .exe under Wine) and packed with a how-to-open
# note into dist/: optum-audit-<version>-linux-x86_64.tar.gz, optum-audit-<version>-windows-x86_64.zip,
# SHA256SUMS.
#
#   tools/release/build.sh [linux|windows|all]     (from the repository root)
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT=$PWD
WHICH=${1:-all}
VERSION=$(grep -o 'set(OPTUM_AUDIT_VERSION [0-9.]*' Core/CMakeLists.txt | awk '{print $2}')
mkdir -p dist
rm -rf build/release-linux build/release-windows

linux() {
  docker run --rm -u "$(id -u):$(id -g)" -v "$ROOT:/src" -w /src quay.io/pypa/manylinux_2_28_x86_64 bash -euc '
    cmake -S . -B build/release-linux -DOPTUM_AUDIT_ONLY=ON -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build build/release-linux -j"$(nproc)" >/dev/null
    strip build/release-linux/Core/optum-audit'
  python3 tools/release/smoke.py build/release-linux/Core/optum-audit
  local d; d=$(mktemp -d)/optum-audit-$VERSION
  mkdir -p "$d" && cp build/release-linux/Core/optum-audit "$d/" && cp tools/release/README-linux.txt "$d/README.txt" && cp tools/release/linux/install.sh tools/release/linux/optum-audit.png "$d/"
  tar -C "$(dirname "$d")" -czf "dist/optum-audit-$VERSION-linux-x86_64.tar.gz" "$(basename "$d")"
}

windows() {
  docker run --rm -v "$ROOT:/src" -w /src ubuntu:24.04 bash -euc '
    trap "chown -R '"$(id -u):$(id -g)"' build/release-windows 2>/dev/null || true" EXIT  # yours again, even if it fails
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq >/dev/null && apt-get install -y -qq cmake make g++-mingw-w64-x86-64-posix gcc-mingw-w64-x86-64-posix >/dev/null
    cmake -S . -B build/release-windows -DOPTUM_AUDIT_ONLY=ON -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=tools/release/mingw-w64.cmake >/dev/null
    cmake --build build/release-windows -j"$(nproc)" >/dev/null
    x86_64-w64-mingw32-strip build/release-windows/Core/optum-audit.exe
    true'
  python3 tools/release/smoke.py build/release-windows/Core/optum-audit.exe --wine
  local d; d=$(mktemp -d)/optum-audit-$VERSION
  mkdir -p "$d" && cp build/release-windows/Core/optum-audit.exe "$d/" && cp tools/release/README-windows.txt "$d/README.txt"
  (cd "$(dirname "$d")" && python3 -c "import shutil,sys; shutil.make_archive(sys.argv[1], 'zip', '.', sys.argv[2])" \
     "$ROOT/dist/optum-audit-$VERSION-windows-x86_64" "$(basename "$d")")
}

case "$WHICH" in
  linux) linux ;;
  windows) windows ;;
  all) linux; windows ;;
  *) echo "usage: $0 [linux|windows|all]" >&2; exit 2 ;;
esac
(cd dist && sha256sum optum-audit-"$VERSION"-* > SHA256SUMS && cat SHA256SUMS)
