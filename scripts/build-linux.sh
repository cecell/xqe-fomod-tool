#!/usr/bin/env bash
# Builds the C++ ModInstaller.Native for linux-x64 (GCC, vcpkg x64-linux) and runs the test
# suite against the .NET reference records (tests/reference/records.jsonl).
# Run inside WSL/Ubuntu: scripts/build-linux.sh [--no-test]
# The build directory lives on the Linux file system (fast) and defaults to
# ~/.cache/xqe-fomod-tool/linux-release; artifacts are copied to build/linux-release.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export PATH="$HOME/.local/bin:$PATH"
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
export VCPKG_MAX_CONCURRENCY="${VCPKG_MAX_CONCURRENCY:-12}"
export FOMOD_LINUX_BUILD_DIR="${FOMOD_LINUX_BUILD_DIR:-$HOME/.cache/xqe-fomod-tool/linux-release}"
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
