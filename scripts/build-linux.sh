#!/usr/bin/env bash
# Builds the C++ ModInstaller.Native for linux-x64 (GCC 13, vcpkg x64-linux) and runs the test
# suite against the .NET reference records (tests/reference/records.jsonl).
# Run inside WSL Ubuntu 24.04 through a login shell (it sets VCPKG_ROOT):
#   wsl.exe -d Ubuntu-24.04 --cd <checkout> -- bash -lc 'scripts/build-linux.sh [--no-test]'
# The build directory lives on the Linux file system and defaults to
# ~/build/xqe-fomod-tool/linux-release; artifacts are copied to build/linux-release.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
export VCPKG_MAX_CONCURRENCY="${VCPKG_MAX_CONCURRENCY:-12}"
export FOMOD_LINUX_BUILD_DIR="${FOMOD_LINUX_BUILD_DIR:-$HOME/build/xqe-fomod-tool/linux-release}"
g++ --version | head -1
cd "$ROOT"
cmake --preset linux-release
cmake --build --preset linux-release --parallel 12
mkdir -p "$ROOT/build/linux-release"
if [[ "$(realpath "$FOMOD_LINUX_BUILD_DIR")" != "$(realpath "$ROOT/build/linux-release")" ]]; then
  for f in ModInstaller.Native.so fomod-tool fomod-test fomod-abi-probe; do
    cp "$FOMOD_LINUX_BUILD_DIR/$f" "$ROOT/build/linux-release/"
  done
fi
if [[ "${1:-}" != "--no-test" ]]; then
  "$FOMOD_LINUX_BUILD_DIR/fomod-test" --lib "$FOMOD_LINUX_BUILD_DIR/ModInstaller.Native.so" --data "$ROOT/tests/data" \
    --cases "$ROOT/tests/cases" --expect "$ROOT/tests/reference/records.jsonl"
fi
