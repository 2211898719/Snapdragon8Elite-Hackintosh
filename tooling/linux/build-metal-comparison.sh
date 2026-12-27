#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Pin all comparison tools to the same two externally verified CDHashes.
set -euo pipefail
[[ $(uname -s) == Linux ]] || { echo "Linux cross toolchain required" >&2; exit 1; }
a=${1:-}
b=${2:-}
if [[ $# != 2 || ! $a =~ ^[a-f0-9]{40}$ || ! $b =~ ^[a-f0-9]{40}$ || $a == "$b" ]]; then
    echo "usage: $0 cdhash-a cdhash-b" >&2
    exit 2
fi
cd "$(dirname "$0")/../.."
cc=${DARWIN_CLANG:-${UNIXNU_TOOLCHAIN:-/opt/unixnu-linux}/llvm/bin/clang}
sdk=${MACOS_SDK:-${SDK:-}}
linker=${DARWIN_LLD:-$(command -v ld64.lld || true)}
[[ -f $sdk/usr/lib/libSystem.tbd && -x $cc && -x $linker ]] || exit 1
output=${OUTPUT_DIR:-out/device-checks}
mkdir -p "$output"
build_metal_check() {
    local name=$1
    shift
    local dest=$output/$name
    "$cc" -target arm64e-apple-macos14.0 -isysroot "$sdk" -fobjc-arc -fblocks -O2 \
        -Wall -Wextra -Werror -Wno-deprecated-declarations -Wno-unguarded-availability-new \
        -mlinker-version=1115.7.3 --ld-path="$linker" -Wl,-fixup_chains -Wl,-headerpad,0x400 \
        "$@" -framework Metal -framework Foundation -o "$dest"
    python3 tooling/k27/sign_macho_4k.py --identifier "org.piano.check.$name" "$dest"
    python3 tooling/k27/sign_macho_4k.py --verify "$dest"
    sha256sum "$dest"
}
src=tooling/native/piano-metal-sustain
for kind in pinned standard; do
    flags=()
    if [[ $kind == pinned ]]; then
        flags+=(-DPIANO_TEST_PLUGIN_A="\"$a\"" -DPIANO_TEST_PLUGIN_B="\"$b\"" -framework IOKit -framework Security)
    fi
    build_metal_check "$kind-check" "${flags[@]}" tooling/native/piano-metal-check.m \
        -framework MetalPerformanceShaders -framework MetalPerformanceShadersGraph
    build_metal_check "$kind-matrix" "${flags[@]}" tooling/native/piano-metal-matrix.m \
        -framework MetalPerformanceShaders
    build_metal_check "$kind-heap" "${flags[@]}" tooling/native/piano-metal-heap.m
    build_metal_check "$kind-frame" "${flags[@]}" "$src/piano-metal-sustain.m" "$src/scene.m" \
        -framework AppKit -framework CoreGraphics -framework QuartzCore
done
