#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Linux cross build. These are on-demand command line diagnostics, never installed at boot.
set -euo pipefail
[[ $(uname -s) == Linux ]] || { echo "Requires the Linux cross toolchain" >&2; exit 1; }
cd "$(dirname "$0")/../.."
output=${OUTPUT_DIR:-out/device-checks}
sdk=${MACOS_SDK:-${SDK:-}}
cc=${DARWIN_CLANG:-${UNIXNU_TOOLCHAIN:-/opt/unixnu-linux}/llvm/bin/clang}
linker=${DARWIN_LLD:-$(command -v ld64.lld || true)}
[[ -f $sdk/usr/lib/libSystem.tbd && -x $cc && -x $linker ]] || {
    echo "Set MACOS_SDK, DARWIN_CLANG and DARWIN_LLD to the SDK and Linux tools" >&2
    exit 1
}
mkdir -p "$output"
build_check() {
    local cpu=$1 name=$2
    shift 2
    local dest="$output/$name-$cpu" source="tooling/native/$name.c"
    if [[ $name == piano-metal-check || $name == piano-progress-check || $name == piano-share-check ]]; then
        source="tooling/native/$name.m"
    fi
    "$cc" -target "$cpu-apple-macos14.0" -isysroot "$sdk" -O2 -Wall -Wextra -Werror \
        -mlinker-version=1115.7.3 --ld-path="$linker" -Wl,-fixup_chains -Wl,-headerpad,0x400 \
        "$source" "$@" -o "$dest"
    python3 tooling/k27/sign_macho_4k.py --identifier "org.piano.check.$name.$cpu" "$dest"
    python3 tooling/k27/sign_macho_4k.py --verify "$dest"
}
build_progress() {
    for arch in arm64 arm64e; do
        build_check "$arch" piano-progress-check -fobjc-arc -fblocks -framework Foundation -framework AppKit
        python3 tooling/linux/package-share-check.py "$output/piano-progress-check-$arch"
    done
}
if [[ ${1:-} == progress ]]; then
    build_progress
    exit 0
fi
if [[ ${1:-} == awdl ]]; then
    for arch in arm64 arm64e; do
        build_check "$arch" piano-awdl-check -fblocks -framework Network -framework CoreFoundation
    done
    exit 0
fi
if [[ ${1:-} == share ]]; then
    for arch in arm64 arm64e; do
        build_check "$arch" piano-share-check -fobjc-arc -fblocks -framework Foundation -framework AppKit
    done
    python3 tooling/linux/package-share-check.py "$output/piano-share-check-arm64"
    exit 0
fi
build_progress
for arch in arm64 arm64e; do
    build_check "$arch" piano-awdl-check -fblocks -framework Network -framework CoreFoundation
    build_check "$arch" piano-share-check -fobjc-arc -fblocks -framework Foundation -framework AppKit
done
python3 tooling/linux/package-share-check.py "$output/piano-share-check-arm64"
build_check arm64e piano-mic-diag -framework IOKit -framework CoreFoundation
build_check arm64e piano-cpu-check
build_check arm64e piano-metal-check -fobjc-arc -fblocks -framework Foundation -framework Metal \
    -framework MetalPerformanceShaders -framework MetalPerformanceShadersGraph
build_check arm64e piano-audio-probe -Wno-deprecated-declarations -Wno-unguarded-availability-new \
    -framework CoreAudio -framework CoreFoundation -framework AudioToolbox
