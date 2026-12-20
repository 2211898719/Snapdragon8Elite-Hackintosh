#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# C4: Sync all per-process NativeAdrenoMetalV2-air-cache entries on the target macOS
# into the system-wide read-only shared cache `/Library/GPUBundles/NativeAdrenoMetal.cache/air-v3`
# (preserving 2-hex-char fanout subdirs and 0755/0644 root:wheel permissions so sandboxed
# processes including com.apple.WebKit.GPU get instant cache hits with zero sandbox denies).
set -euo pipefail
MAC_HOST="${MAC_HOST:-user@yoga.local}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/id_ed25519}"

ssh -n -i "$SSH_KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=5 "$MAC_HOST" '
set -euo pipefail
cat > /tmp/x1e-sync-air.sh <<'\''EOS'\''
#!/bin/sh
set -eu
DST="/Library/GPUBundles/NativeAdrenoMetal.cache/air-v3"
mkdir -p "$DST"
BEFORE=$(find "$DST" -type f 2>/dev/null | wc -l | tr -d " ")
for d in $(find /private/var/folders /var/tmp -maxdepth 6 -type d -name "NativeAdrenoMetalV2-air-cache" 2>/dev/null); do
  rsync -a --ignore-existing "$d/" "$DST/" 2>/dev/null || \
  cp -Rn "$d/." "$DST/" 2>/dev/null || true
done
chown -R root:wheel /Library/GPUBundles/NativeAdrenoMetal.cache
find /Library/GPUBundles/NativeAdrenoMetal.cache -type d -exec chmod 755 {} +
find /Library/GPUBundles/NativeAdrenoMetal.cache -type f -exec chmod 644 {} +
CNT=$(find "$DST" -type f | wc -l | tr -d " ")
SZ=$(du -sh "$DST" | awk "{print \$1}")
echo "C4 shared AIR cache synced: before=$BEFORE files=$CNT size=$SZ"
EOS
chmod +x /tmp/x1e-sync-air.sh
if ! sudo -n sh /tmp/x1e-sync-air.sh 2>/dev/null; then
  echo "sync-shared-air-cache: needs passwordless sudo on the target (or run /tmp/x1e-sync-air.sh manually)" >&2; exit 1
fi
rm -f /tmp/x1e-sync-air.sh
'
