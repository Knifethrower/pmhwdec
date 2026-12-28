#!/bin/bash
# WSL: builds and runs tools/mpeg2_pc_test.c with ASan + UBSan on every MPEG-2 clip, one process per clip.
# usage: tools/mpeg2_pc_test.sh [damaged runs per clip, default 100]
set -euo pipefail
cd "$(dirname "$0")/.."
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
clang -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Iinclude -Isrc -o "$B/t" tools/mpeg2_pc_test.c src/mpeg2.c src/stateless.c \
    src/h264.c src/hevc.c src/vp8.c
ls probe/clips/mpeg2_*.m2v | xargs -P 4 -I{} sh -c '"$1" "$2" "$3" > "$1.$(basename "$3").log" 2>&1 || echo "FAILED: $3" >> "$1.failed"' _ "$B/t" "${1:-100}" {}
cat "$B"/t.*.log | grep -v PASS
[ ! -e "$B/t.failed" ] || { cat "$B/t.failed"; exit 1; }
echo PASS
