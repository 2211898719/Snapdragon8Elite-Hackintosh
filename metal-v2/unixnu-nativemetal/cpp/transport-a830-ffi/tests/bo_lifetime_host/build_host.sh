#!/usr/bin/env bash
# Test-only harness build (Debian only). Compiles the ACTIVE vendor sources
# with this harness backend. Never edits production sources or headers.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CPP="$(cd "$HERE/../../.." && pwd)"   # .../cpp
VENDOR="$CPP/transport-a830-ffi/vendor_nmv2"
FFI="$CPP/transport-a830-ffi"
PM4="$CPP/pm4-a830/vendor_nmv2"
BUILD_DIR="${BUILD_DIR:-$HERE/build}"
mkdir -p "$BUILD_DIR"
CC="${CC:-cc}"
BASE=(-std=c11 -D_POSIX_C_SOURCE=200809L -O1 -g -pthread -Wall -Wextra -Werror)
TRANS_CFLAGS=("${BASE[@]}" -I"$HERE" -I"$VENDOR/include" -I"$FFI/include")
PM4_CFLAGS=("${BASE[@]}" -I"$HERE" -I"$PM4/include" -I"$CPP/stage_c/include")
"$CC" "${TRANS_CFLAGS[@]}" -c "$VENDOR/src/nmv2_transport_iokit.c" -o "$BUILD_DIR/nmv2_transport_iokit.o"
"$CC" "${TRANS_CFLAGS[@]}" -c "$FFI/src/nmv2_transport_a830_ffi.c" -o "$BUILD_DIR/nmv2_transport_a830_ffi.c.o"
"$CC" "${PM4_CFLAGS[@]}" -c "$PM4/src/nmv2_pm4_encoder.c" -o "$BUILD_DIR/nmv2_pm4_encoder.o"
"$CC" "${TRANS_CFLAGS[@]}" -c "$HERE/harness_backend.c" -o "$BUILD_DIR/harness_backend.o"
"$CC" "${TRANS_CFLAGS[@]}" -c "$HERE/bo_lifetime_host.c" -o "$BUILD_DIR/bo_lifetime_host.o"
"$CC" "${TRANS_CFLAGS[@]}" -c "$HERE/calloc_wrap.c" -o "$BUILD_DIR/calloc_wrap.o"
"$CC" -pthread -Wl,--wrap=calloc -Wl,--wrap=malloc -o "$BUILD_DIR/bo_lifetime_host" \
  "$BUILD_DIR/bo_lifetime_host.o" "$BUILD_DIR/calloc_wrap.o" "$BUILD_DIR/harness_backend.o" \
  "$BUILD_DIR/nmv2_transport_iokit.o" "$BUILD_DIR/nmv2_transport_a830_ffi.c.o" \
  "$BUILD_DIR/nmv2_pm4_encoder.o" -lm
echo "built $BUILD_DIR/bo_lifetime_host"
