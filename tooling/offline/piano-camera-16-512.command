#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# A read-only inspector by default. Only --activate submits a request to macOS.
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
umask 077
die() { printf 'STOP  %s\n' "$*" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd -P)
app=PianoCamera.app
ext=com.unixnu.PianoCamera.Extension
sub="Contents/Library/SystemExtensions/$ext.systemextension"
action=${1:---check}
case "$action:$#" in
    --verify:1|--check:0|--check:1|--install:1|--activate:1) ;;
    *) die 'Usage: bash Camera.command [--verify | --check | --install | --activate]' ;;
esac
verify_camera() (
    cd "$1"
    [[ -d "$app" && ! -L "$app" ]] || die 'Camera bundle missing or linked.'
    [[ -z $(find "$app" ! -type d ! -type f -print -quit) && $(find "$app" -type f | wc -l) -eq 6 ]] ||
        die 'Unexpected camera bundle contents.'
    shasum -a 256 -c - > /dev/null <<'PINS'
0eeaeb3ee3c30d1dd0d274e4757893d9e4a809554385e1b6d8c4054000923de0  PianoCamera.app/Contents/Info.plist
e4ec0ec55f733730b121fe88423191f802153b08b6b793aeaa727dd1c7720007  PianoCamera.app/Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/Info.plist
961a482aa0bc5da5143c1ced8a278ea98dc0faf622b7190c0c0afea5fb534c82  PianoCamera.app/Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/MacOS/com.unixnu.PianoCamera.Extension
defd65cce4ce91a943c0bdcfae0d097b989174f552ccfa0a7603c16eeb138832  PianoCamera.app/Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/_CodeSignature/CodeResources
c3712f61414abf455c1bc884894cff07146bd39eb38bf4694e15cbd4d76cf3d3  PianoCamera.app/Contents/MacOS/PianoCamera
58241970b37b53e3eedd4dec06d8e34b42eab6fdd574e47848b4b905179c820d  PianoCamera.app/Contents/_CodeSignature/CodeResources
PINS
    codesign --verify --deep --strict "$app"
    codesign --verify --strict "$app/$sub"
    [[ $(plutil -extract CFBundleVersion raw "$app/$sub/Contents/Info.plist") == 3 ]] ||
        die 'Wrong camera build.'
    printf 'PASS  Camera host and extension, 6 file hashes and signatures\n'
)
if [[ $action == --verify ]]; then
    verify_camera "$here"
    exit
fi
[[ $action == --install || $EUID != 0 ]] || die 'Use a logged-in user session. Do not run this command as root.'
[[ $(sysctl -n kern.osversion) == 26C5035r && $(sysctl -n hw.memsize) == 16162627584 ]] ||
    die 'Not the 16 GB macOS 27.3 tablet.'
args=$(sysctl -n kern.piano_bootargs)
for flag in piano-dpu-modes=120 piano-camera=5 piano-audio-recover-stereo=2 data-persist=2; do
    [[ " $args " == *" $flag "* ]] || die "Missing $flag"
done
camera=$(ioreg -rn PianoCamera -l -w0)
[[ $camera == *'"piano-camera-live" = Yes'* && $camera == *'"piano-camera-pix" = 1'* ]] ||
    die 'Live NV12 camera path unavailable.'
if [[ $action == --install ]]; then
    [[ $EUID == 0 ]] || die 'Explicit --install needs administrator privileges.'
    [[ -d /Applications && ! -L /Applications && -d /private/var/root && ! -L /private/var/root ]] ||
        die 'Unexpected installation paths.'
    verify_camera "$here"
    dst="/Applications/$app"
    [[ -d $dst && ! -L $dst && -z $(find "$dst" \( ! -user root -o ! -group wheel -o -type l -o -perm -020 -o -perm -002 \) -print -quit) ]] ||
        die 'Unrecognized installed camera. This update only supports the existing project bundle.'
    [[ $(sysctl -n machdep.piano_camera_af_state) == *'stream=off'* ]] || die 'Close camera users first.'
    for process in 'Photo Booth' FaceTime PianoCameraCapture; do
        if pgrep -x "$process" >/dev/null; then die "Close $process first."; fi
    done
    if [[ $(shasum -a 256 "$dst/Contents/MacOS/PianoCamera" | cut -c1-64) == c3712f61414abf455c1bc884894cff07146bd39eb38bf4694e15cbd4d76cf3d3 ]]; then
        # A complete installation may still have old boot staging. Check that separately.
        current=1
    else
        current=0
    fi
    if [[ $current == 0 ]]; then
        (
            cd /Applications
            [[ $(find "$app" -type f | wc -l) -eq 6 ]] || die 'Unexpected old camera build.'
            shasum -a 256 -c - >/dev/null <<'OLD'
567c9a87634dd3d2a72d1a80f56cb239a549b8a23cf3f0103c4faa4b322f948a  PianoCamera.app/Contents/Info.plist
7efcda465374b252c50d2aaf1169c099dbcb6744ec1dab8e29ef17316091b25e  PianoCamera.app/Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/Info.plist
c5ff982a6a33fcf359271d42ff7d65de40fc75788319d616d8a7a13fbf8601f1  PianoCamera.app/Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/MacOS/com.unixnu.PianoCamera.Extension
defd65cce4ce91a943c0bdcfae0d097b989174f552ccfa0a7603c16eeb138832  PianoCamera.app/Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/_CodeSignature/CodeResources
aca01ca06f552eb58526abb73f04896152bd271292670d2e3bce47851188f8a5  PianoCamera.app/Contents/MacOS/PianoCamera
b35b7fd2e4356cfcebabeba69a98939ece95ba39f68551fe683c03849aa51ef9  PianoCamera.app/Contents/_CodeSignature/CodeResources
OLD
            codesign --verify --deep --strict "$app"
        )
        saved=$(mktemp -d /private/var/root/PianoCameraRollback.XXXXXXXX)
        printf 'Private previous camera host will be kept under %s/old\n' "$saved"
        mkdir -m 700 "$saved/old" "$saved/new"
        for path in "Contents/Info.plist" "Contents/_CodeSignature/CodeResources" "Contents/MacOS/PianoCamera" \
                    "$sub/Contents/Info.plist" "$sub/Contents/_CodeSignature/CodeResources" "$sub/Contents/MacOS/$ext"; do
            mode=644
            if [[ $path == */MacOS/* ]]; then mode=755; fi
            mkdir -p "$saved/new/$app/${path%/*}"
            /usr/bin/install -o root -g wheel -m "$mode" "$here/$app/$path" "$saved/new/$app/$path"
        done
        find "$saved/new/$app" -type d -exec chmod 755 {} +
        verify_camera "$saved/new"
        mv "$dst" "$saved/old/$app"
        if ! mv "$saved/new/$app" "$dst"; then
            [[ -e "$dst" || -L "$dst" ]] || mv "$saved/old/$app" "$dst"
            die 'Host replacement failed. Keep the recovery directory.'
        fi
    fi
    verify_camera /Applications
    printf 'Host ready. Check project boot staging with piano-camera-stage.pl, then activate as a logged-in user.\n'
    exit
fi
verify_camera /Applications
tool=/Applications/PianoCamera.app/Contents/MacOS/PianoCamera
if [[ $action == --activate ]]; then
    [[ $(sysctl -n machdep.piano_camera_af_state) == *'stream=off'* ]] ||
        die 'Close camera users before activation.'
    for process in 'Photo Booth' FaceTime PianoCameraCapture; do
        if pgrep -x "$process" >/dev/null; then die "Close $process first."; fi
    done
    printf 'Confirm the system request yourself in Camera Extensions if asked.\n'
    "$tool" activate 60 || {
        code=$?
        case $code in
            3) printf 'WAIT  Approve the extension, then use --check.\n' ;;
            4) printf 'WAIT  A normal restart is required.\n' ;;
        esac
        exit "$code"
    }
fi
"$tool" properties 10
entries=$(systemextensionsctl list | grep -F "$ext (") || die 'No camera extension registered.'
printf '%s\n' "$entries"
if [[ "$entries" != *"$ext (1.1/3)"* || "$entries" != *'[activated enabled]'* || "$entries" == *$'\n'* ]]; then
    printf 'WAIT  Check Camera Extensions. Only build 1.1/3 should be registered and enabled.\n'
    exit 3
fi
# Multiple entries may be approved at the same time. Check the actual provider, not the host.
live=$(ps -axo comm= | awk '$0 ~ /^\/Library\/SystemExtensions\/[0-9A-Fa-f-]+\/com[.]unixnu[.]PianoCamera[.]Extension[.]systemextension\/Contents\/MacOS\/com[.]unixnu[.]PianoCamera[.]Extension$/ { print }')
if [[ -z "$live" || "$live" == *$'\n'* || ! -f "$live" || -L "$live" ]]; then
    printf 'WAIT  No unique running camera extension. Check Camera Extensions, then recheck.\n'
    exit 3
fi
if [[ $(shasum -a 256 "$live" | cut -c1-64) != 961a482aa0bc5da5143c1ced8a278ea98dc0faf622b7190c0c0afea5fb534c82 ]]; then
    printf 'WAIT  The active provider is not the packaged build. Check for an older enabled copy.\n'
    exit 3
fi
printf 'PASS  The running provider matches the packaged build. Check the preview in Photo Booth.\n'
