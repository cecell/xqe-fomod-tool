#!/usr/bin/env bash
# Checks the Linux build: ModInstaller.Native.so exports exactly src/exports.txt, and the .so
# and fomod-tool need nothing beyond the C library (libstdc++, libgcc and every dependency
# are linked in). Prints the newest glibc symbol version used: the oldest glibc it runs on.
#   scripts/check-binaries.sh [build dir]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIR="${1:-$ROOT/build/linux-release}"
SO="$DIR/ModInstaller.Native.so"
TOOL="$DIR/fomod-tool"
failed=0

want="$(grep -v '^\s*$' "$ROOT/src/exports.txt" | tr -d '\r' | sort)"
got="$(nm -D --defined-only "$SO" | awk '$2 ~ /^[TW]$/ {print $3}' | sort)"
if [[ "$want" != "$got" ]]; then
  echo "exports differ from src/exports.txt:"
  diff <(echo "$want") <(echo "$got") | sed 's/^</  missing/; s/^>/  extra  /' | grep -E 'missing|extra' || true
  failed=1
else
  echo "exports: $(echo "$got" | wc -l), as listed in src/exports.txt"
fi

allowed='^(linux-vdso\.so\.1|libc\.so\.6|libm\.so\.6|libpthread\.so\.0|libdl\.so\.2|/lib64/ld-linux-x86-64\.so\.2|ld-linux-x86-64\.so\.2)$'
for bin in "$SO" "$TOOL"; do
  deps="$(ldd "$bin" | awk '{print $1}')"
  echo "$(basename "$bin") needs: $(echo $deps)"
  bad="$(echo "$deps" | grep -Ev "$allowed" || true)"
  if [[ -n "$bad" ]]; then
    echo "  not allowed: $(echo $bad)"
    failed=1
  fi
  glibc="$(objdump -T "$bin" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
  echo "  newest glibc symbol: ${glibc:-none}"
done
exit $failed
