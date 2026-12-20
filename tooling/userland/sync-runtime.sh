#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
ROOT=/; APPLY=0; FIX_APPLE=0; CLEAN_GPU_FLOOR=0
GPU_BUNDLE=; THERMALD_BIN=; BT_RUNTIME_DIR=; HAL_BUNDLE=
usage() { echo 'sync-runtime.sh [--root DIR] [--apply] [--gpu-bundle PATH] [--fix-apple-dir] [--clean-legacy-gpu-floor] [--thermald-bin PATH] [--bt-runtime-dir PATH] [--hal-bundle PATH]'; }
while (($#)); do
  case $1 in
    --root) ROOT=$2; shift 2 ;; --apply) APPLY=1; shift ;;
    --gpu-bundle) GPU_BUNDLE=$2; shift 2 ;; --fix-apple-dir) FIX_APPLE=1; shift ;;
    --clean-legacy-gpu-floor) CLEAN_GPU_FLOOR=1; shift ;;
    --thermald-bin) THERMALD_BIN=$2; shift 2 ;; --bt-runtime-dir) BT_RUNTIME_DIR=$2; shift 2 ;;
    --hal-bundle) HAL_BUNDLE=$2; shift 2 ;; -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done
[[ -d $ROOT ]] || { echo 'root directory does not exist' >&2; exit 2; }
ROOT=$(cd "$ROOT" && pwd -P)
SCRIPT_DIR=$(cd "$(dirname "$0")/../.." && pwd -P)
STAMP=$(date -u +%Y%m%dT%H%M%SZ)
STATE="$ROOT/private/var/db/piano-userland"
BACKUP="$STATE/backups/$STAMP"
RECEIPT="$STATE/receipt.tsv"
CHANGES=0
target() { printf '%s%s' "${ROOT%/}" "$1"; }
if ((APPLY)); then mkdir -p "$STATE"; [[ -e $RECEIPT ]] || : > "$RECEIPT"; fi
backup_file() {
  local src=$1 out="$BACKUP/$(basename "$1")"
  if [[ -e $src || -L $src ]]; then
    if ((APPLY)); then mkdir -p "$BACKUP"; cp -a "$src" "$out"; fi
  fi
}
install_file() {
  local src=$1 dst=$2 mode=$3 label=$4 current owner
  [[ -f $src ]] || { echo "missing source: $src" >&2; return 1; }
  current=$(stat -f %Lp "$dst" 2>/dev/null || stat -c %a "$dst" 2>/dev/null || true)
  owner=$(stat -f '%Su:%Sg' "$dst" 2>/dev/null || true)
  if [[ $ROOT != / ]]; then owner=root:wheel; fi
  if [[ -f $dst ]] && cmp -s "$src" "$dst" && [[ $current == "$mode" && $owner == root:wheel ]]; then echo "unchanged $label"; return 0; fi
  echo "would install $label"; CHANGES=$((CHANGES + 1)); ((APPLY)) || return 0
  backup_file "$dst"; mkdir -p "$(dirname "$dst")"; cp "$src" "$dst"; chmod "$mode" "$dst"
  if [[ $ROOT == / ]]; then chown root:wheel "$dst"; fi
  printf '%s\t%s\t%s\n' "$STAMP" "$label" "$(shasum -a 256 "$dst" | awk '{print $1}')" >> "$RECEIPT"
}
install_tree() {
  local src=$1 dst=$2 label=$3
  [[ -d $src ]] || { echo "missing directory: $src" >&2; return 1; }
  if [[ -d $dst ]] && diff -qr "$src" "$dst" >/dev/null 2>&1; then echo "unchanged $label"; return 0; fi
  echo "would install $label"; CHANGES=$((CHANGES + 1)); ((APPLY)) || return 0
  backup_file "$dst"; mkdir -p "$(dirname "$dst")"
  # An already-restricted bundle on the live root cannot be rm -rf'd: clear SF_RESTRICTED first (Darwin only).
  if [[ $ROOT == / && -e $dst ]]; then chflags -R norestricted "$dst" 2>/dev/null || true; fi
  rm -rf "$dst"; cp -R "$src" "$dst"; chmod -R go-w "$dst"
  if [[ $ROOT == / ]]; then chown -R root:wheel "$dst"; chflags -R restricted "$dst" 2>/dev/null || true; fi
  printf '%s\t%s\t%s\n' "$STAMP" "$label" "$(find "$dst" -type f -exec shasum -a 256 {} \; | shasum -a 256 | awk '{print $1}')" >> "$RECEIPT"
}
install_file "$SCRIPT_DIR/tooling/native/piano-persist/piano-persist.sh" "$(target /usr/local/libexec/piano-persist)" 755 piano-persist
install_file "$SCRIPT_DIR/tooling/native/piano-persist/org.piano.persist.plist" "$(target /Library/LaunchDaemons/org.piano.persist.plist)" 644 piano-persist-plist
install_file "$SCRIPT_DIR/tooling/native/piano-policy-agent/piano-policy-agent.sh" "$(target /usr/local/libexec/piano-policy-agent)" 755 piano-policy-agent
install_file "$SCRIPT_DIR/tooling/native/piano-policy-agent/com.unixnu.piano-policy-agent.plist" "$(target /Library/LaunchDaemons/com.unixnu.piano-policy-agent.plist)" 644 policy-agent-plist
if [[ -n $THERMALD_BIN ]]; then
  install_file "$THERMALD_BIN" "$(target /usr/local/libexec/piano-thermald)" 755 piano-thermald
  install_file "$SCRIPT_DIR/drivers/PianoThermal/thermald/org.piano.thermald.plist" "$(target /Library/LaunchDaemons/org.piano.thermald.plist)" 644 thermald-plist
fi
if [[ -n $BT_RUNTIME_DIR ]]; then install_tree "$BT_RUNTIME_DIR" "$(target /private/var/piano/bluetooth-path1)" bluetooth-runtime; fi
if [[ -n $HAL_BUNDLE ]]; then install_tree "$HAL_BUNDLE" "$(target /Library/Audio/Plug-Ins/HAL/PianoMicNS.driver)" PianoMicNS-HAL; fi
if [[ -n $GPU_BUNDLE ]]; then
  install_tree "$GPU_BUNDLE" "$(target /Library/GPUBundles/NativeAdrenoMetalV2.bundle)" NativeAdrenoMetalV2
  echo 'Check codesign CDHash and synchronize the matching TrustCache after installation.'
fi
APPLE=$(target /Library/Apple)
if ((FIX_APPLE)) && [[ -L $APPLE ]]; then
  link=$(readlink "$APPLE")
  case $link in
    /System/Volumes/*|/System/Library/*)
      echo 'would migrate /Library/Apple symlink'; CHANGES=$((CHANGES + 1))
      if ((APPLY)); then
        backup_file "$APPLE"; source_path="$ROOT$link"; tmp="$APPLE.piano-tmp.$$"
        [[ -d $source_path ]] || { echo 'refusing SystemOS target that is not a readable directory' >&2; exit 1; }
        mkdir -p "$(dirname "$APPLE")" "$tmp"
        mode=$(stat -f %Lp "$source_path" 2>/dev/null || stat -c %a "$source_path")
        uid=$(stat -f %u "$source_path" 2>/dev/null || stat -c %u "$source_path")
        gid=$(stat -f %g "$source_path" 2>/dev/null || stat -c %g "$source_path")
        cp -a "$source_path/." "$tmp/"
        chmod "$mode" "$tmp"
        rm "$APPLE"; mv "$tmp" "$APPLE"; [[ $ROOT != / ]] || chown "$uid:$gid" "$APPLE"
        printf '%s\t%s\t%s\n' "$STAMP" fix-apple-dir migrated >> "$RECEIPT"
      fi ;;
    *) echo 'refusing unknown /Library/Apple symlink target' >&2; exit 1 ;;
  esac
elif ((FIX_APPLE)); then echo '/Library/Apple is already a directory or absent'; fi
if ((CLEAN_GPU_FLOOR)); then
  LEGACY=$(target /Library/LaunchDaemons/org.droidvm.run.0.plist)
  LEGACY_XML=
  if [[ -f $LEGACY ]] && command -v plutil >/dev/null 2>&1; then
    LEGACY_XML=$(plutil -convert xml1 -o - "$LEGACY" 2>/dev/null || true)
  fi
  if [[ -n $LEGACY_XML ]] && printf '%s' "$LEGACY_XML" | grep -q 'machdep.piano_gpu_input_floor=607'; then
    echo 'would remove exact legacy gpu_input_floor=607 override'; CHANGES=$((CHANGES + 1))
    if ((APPLY)); then
      backup_file "$LEGACY"; tmp="$LEGACY.piano-tmp.$$"; printf '%s\n' "$LEGACY_XML" > "$tmp"
      # Strip the whole sysctl clause (an optional leading "; " and the optional /usr/sbin/ prefix included), so a
      # "; "-chained ProgramArguments string keeps its other commands and none is left dangling.
      perl -0pi -e 's/(?:;\s*)?(?:\/usr\/sbin\/)?sysctl(?:\s+-w)?\s+machdep\.piano_gpu_input_floor=607\b//g' "$tmp"
      if grep -q 'machdep.piano_gpu_input_floor=607' "$tmp"; then echo 'gpu_input_floor=607 survived the strip' >&2; rm -f "$tmp"; exit 1; fi
      plutil -lint "$tmp" >/dev/null
      chmod 644 "$tmp"
      if [[ $ROOT == / ]]; then chown root:wheel "$tmp"; fi
      mv "$tmp" "$LEGACY"
      printf '%s\t%s\t%s\n' "$STAMP" clean-legacy-gpu-floor removed >> "$RECEIPT"
    fi
  else echo 'legacy GPU floor override absent'; fi
fi
echo "mode=$([[ $APPLY == 1 ]] && echo apply || echo dry-run) changes=$CHANGES backup=$BACKUP"
