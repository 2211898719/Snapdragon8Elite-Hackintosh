#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run on the tablet with the built-in shell. No developer tools required.
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
umask 077
name=NativeAdrenoMetalV2Client2
parent=/Library/GPUBundles
dest="$parent/$name.bundle"
pin=5e7115b43addbfd82934401ed4ef9565af335b1b
action=${1:---check}
fail() { printf 'STOP  %s\n' "$*" >&2; exit 1; }
case "$action:$#" in
    --check:0|--check:1|--state:2|--install:1) ;;
    *) fail 'Usage: bash Client2.command [--check | --state NEW_FILE | --install]' ;;
esac
[[ $(sysctl -n kern.osversion) == 26C5035r && $(sysctl -n hw.ncpu) == 8 ]] ||
    fail 'Expected the tablet running macOS 27.3 (26C5035r).'
[[ $(sysctl -n hw.memsize) == 16162627584 ]] || fail 'Unexpected RAM layout.'
args=$(sysctl -n kern.piano_bootargs)
for token in piano-mem-mode=adopted piano-dpu-modes=120 native-ufs-root-part=macos data-persist=2; do
    [[ " $args " == *" $token "* ]] || fail "Missing $token"
done
state=$(sysctl -n machdep.piano_data_io | awk '
    {for (i=1;i<=NF;i++) {split($i,p,"="); a[p[1]]=p[2]}}
    END {
        if (a["state"]!="2" || a["persist"]!="2" || a["ram"]!="1" || a["scratch"]!="0" ||
            a["reset_after"]!="0" || a["errors"]!="0" || a["lba"]!=a["bound"] ||
            a["lba"] !~ /^[1-9][0-9]*$/ || a["pages"] !~ /^[1-9][0-9]*$/ ||
            a["seed"] !~ /^[0-9a-f]+$/ || length(a["seed"])!=8 || a["seed"]=="00000000" ||
            a["seed"]!=a["store_seed"]) exit 1
        printf "seed=%s\nlba=%s\npages=%s\n",a["seed"],a["lba"],a["pages"]
    }') || fail 'Expected a healthy, matching RAM boot and persistent Data store.'
verify() (
    local bundle=$1
    [[ -d "$bundle" && ! -L "$bundle" ]] || fail 'Missing or linked Client2 bundle.'
    cd "$bundle"
    [[ -z $(find . -type l -print -quit) && $(find . -type f | wc -l) -eq 4 ]] ||
        fail 'Unexpected Client2 contents.'
    shasum -a 256 -c - >/dev/null <<'DIGESTS'
f153383c7cc11a22cf47715ef43af1ba1cbb0ca1bac868bdd68c25f4ee1d59b1  Contents/Info.plist
729b54019a47ad47b3374666738b258d9a94fe3adf2b76218fb0668e99b0ca66  Contents/Resources/NativeAdrenoMetalV2.publish
0b19d4185c2cd01f88cfaeab047dd6b357888b409d4670a5f6b35343af87bb57  Contents/_CodeSignature/CodeResources
18a3dd60f83140e07e5cf7aa048504126b05cee7baf7faea2beb9c9112586c2b  Contents/MacOS/NativeAdrenoMetalV2Client2
DIGESTS
    codesign --verify --strict "Contents/MacOS/$name"
    codesign -dv --verbose=4 "Contents/MacOS/$name" 2>&1 | grep -Fx "CDHash=$pin" >/dev/null
)
[[ -d "$parent" && ! -L "$parent" && $(stat -f %u "$parent") == 0 ]] ||
    fail 'Missing or unexpected system GPU bundle directory.'
if [[ -e "$dest" || -L "$dest" ]]; then
    verify "$dest"
elif [[ "$action" == --install ]]; then
    [[ $EUID == 0 ]] || fail 'Explicit --install requires administrator privileges.'
    here=$(cd "$(dirname "$0")" && pwd -P)
    source_bundle="$here/../payloads/$name.bundle"
    verify "$source_bundle"
    tmp=$(mktemp -d "$parent/.piano-client.XXXXXXXX")
    trap 'rm -rf -- "$tmp"' EXIT
    mkdir -p "$tmp/client/Contents/"{MacOS,Resources,_CodeSignature}
    for part in Info.plist "MacOS/$name" Resources/NativeAdrenoMetalV2.publish _CodeSignature/CodeResources; do
        cp "$source_bundle/Contents/$part" "$tmp/client/Contents/$part"
    done
    chown -R root:wheel "$tmp/client"
    chmod -R a+rX,go-w "$tmp/client"
    chmod 755 "$tmp/client/Contents/MacOS/$name"
    verify "$tmp/client"
    [[ ! -e "$dest" && ! -L "$dest" ]] || fail 'Destination appeared. Refusing replacement.'
    mv -n "$tmp/client" "$dest"
    verify "$dest"
else
    fail 'Client2 is absent. Check the installation guide before using --install.'
fi
[[ -z $(find "$dest" ! -user root -print -quit) ]] || fail 'Unexpected Client2 ownership.'
printf 'PASS  16 GB, 120 Hz, 26C5035r, persistent Data, Client2 digest and signature\n'
if [[ "$action" == --state ]]; then
    [[ ! -e "$2" && ! -L "$2" ]] || fail 'Choose a new private file.'
    (set -C; printf 'format=1\nbuild=26C5035r\nclient=%s\n%s\n' "$pin" "$state" > "$2")
    printf 'PASS  Local state saved. Keep this file private.\n'
fi
