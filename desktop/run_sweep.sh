#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OBJ_DIR="${OBJ_DIR:-/tmp/dsp_obj_64}"
OUT_BIN="${OUT_BIN:-/tmp/deluge_dsp_sweep}"

cd "$REPO_ROOT"

clang++-19 -std=c++23 -stdlib=libc++ -fno-rtti -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g \
  -DUSE_TASK_MANAGER=1 \
  -include desktop/platform/desktop_compat.h \
  -Idesktop -Idesktop/fatfs_posix -Idesktop/platform \
  -Isrc -Isrc/deluge -Isrc/NE10/inc -Isrc/OSLikeStuff -Isrc/deluge/version -Ibuild/src/deluge/version \
  -I/tmp/simde/simde -Ibuild/_deps/argon-src/include \
  desktop/dsp_sweep_test.cpp \
  "$OBJ_DIR"/*.o \
  -lm -o "$OUT_BIN"

exec "$OUT_BIN"
