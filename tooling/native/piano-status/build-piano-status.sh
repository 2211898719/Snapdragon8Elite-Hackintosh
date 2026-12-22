#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Ported from counhopig/xiaomipad-8pro-macos-linux (userland/menubar), remapped
# to this tree's kernel service surface (PianoThermal TemperaturesDeciC,
# PianoBattery PianoCharge* keys, PianoPower PianoChargerText,
# machdep.piano_gpu_*/piano-dpu-refresh-hz sysctls).
# Build PianoStatus (the menu bar telemetry and power panel agent) with the
# k27 Debian cross chain: pure ObjC TUs (no C++), arm64e-apple-macos14.0,
# ad-hoc signed, staged as PianoStatus.app (Info.plist + icon + lproj tables)
# into out/piano-status, then the launchd job plist copied alongside. Runs the
# three host-side test programs first (pure C/C11 + the Python localization
# table checker). Prints the output directory.
#   environment: SDK (default xcrun --sdk macosx --show-sdk-path),
#                MACOSX_MIN (deployment target, default 14.0)
set -euo pipefail
D=$(cd "$(dirname "$0")/../../.." && pwd)
P=$D/tooling/native/piano-status
O=$D/out/piano-status
SDK=${SDK:-$(xcrun --sdk macosx --show-sdk-path)}
MIN=${MACOSX_MIN:-14.0}

mkdir -p "$O"
python3 "$P/tests/localization_test.py" >&2
for t in format_test version_test; do
  T="$O/$t"
  if xcrun clang -target arm64e-apple-macos14.0 -isysroot "$SDK" -std=c11 \
       -Wall -Wextra -Werror -I "$P" "$P/tests/$t.c" -o "$T" 2>/dev/null; then
    "$T" >&2
  else
    echo "note: cross host test $t needs the Debian Linux chain (see AGENTS.md);" \
         "skipping here" >&2
  fi
done

mkdir -p "$O/PianoStatus.app/Contents/MacOS" \
         "$O/PianoStatus.app/Contents/Resources"
DEFINES=(-DPIANO_DEVICE_NAME='"Xiaomi Pad 8 Pro"'
         -DPIANO_PROJECT_NAME='"Snapdragon8Elite-Hackintosh"'
         -DPIANO_PROJECT_REPO='"mccding/Snapdragon8Elite-Hackintosh"'
         -DPIANO_AUTHOR_PILL='"@mccding"'
         -DPIANO_BRANCH='"main"')
xcrun clang -target arm64e-apple-macos14.0 -isysroot "$SDK" \
  -fobjc-arc -fblocks -O2 -Wall -Wextra -Werror "${DEFINES[@]}" \
  "$P/SystemMetrics.m" "$P/UpdateChecker.m" "$P/MenuBarRenderer.m" \
  "$P/StatusPopoverView.m" "$P/main.m" \
  -framework AppKit -framework Foundation -framework CoreFoundation \
  -framework CoreGraphics -framework QuartzCore -framework CoreServices \
  -framework ApplicationServices -framework IOKit \
  -lobjc -o "$O/PianoStatus.app/Contents/MacOS/PianoStatus"
cp "$P/Info.plist" "$O/PianoStatus.app/Contents/Info.plist"
cp "$P/AppIcon.icns" "$O/PianoStatus.app/Contents/Resources/AppIcon.icns"
cp -R "$P/en.lproj" "$P/zh-Hans.lproj" "$O/PianoStatus.app/Contents/Resources/"
codesign -f -s - "$O/PianoStatus.app/Contents/MacOS/PianoStatus"
codesign -v "$O/PianoStatus.app/Contents/MacOS/PianoStatus"
codesign -dv "$O/PianoStatus.app/Contents/MacOS/PianoStatus" 2>&1 \
  | grep -E "^CDHash=|^Hash type|flags" >&2 || true
cp "$P/com.unixnu.piano-status.plist" "$O/"
plutil -lint "$O/com.unixnu.piano-status.plist" >&2
echo "$O"