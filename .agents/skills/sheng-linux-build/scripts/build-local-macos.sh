#!/usr/bin/env bash
set -euo pipefail

TAG="${1:?Usage: build-local-macos.sh <tag>}"
HOME_LOCAL="/home/Tony/unixnu-local"
CLEAN_SRC="$HOME_LOCAL/src/UniXNU-clean"
TREE="$CLEAN_SRC/out/sheng/macos-27.3-26C5035r/sheng_macos/tree"
WORK="$CLEAN_SRC/out/sheng/macos-27.3-26C5035r/sheng_macos"
OBJ="$TREE/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
LLVM="$HOME_LOCAL/tools/llvm/bin"
CLT="$HOME_LOCAL/toolchain/CommandLineTools/usr"
OUT_IMG="$HOME_LOCAL/out/boot-12g-8pro-${TAG}.img"
if [[ -f "$HOME_LOCAL/$TAG/kernel.macho.gpuaddon" && -f "$HOME_LOCAL/$TAG/kernel.macho.trustcache" ]]; then
  export GPU_ADDON="${GPU_ADDON:-$HOME_LOCAL/$TAG/kernel.macho.gpuaddon}"
  export TRUST_CACHE="${TRUST_CACHE:-$HOME_LOCAL/$TAG/kernel.macho.trustcache}"
else
  export GPU_ADDON="${GPU_ADDON:-$HOME_LOCAL/v7-runtime/EFI/UniXNU/Payloads/kernel.macho.gpuaddon}"
  export TRUST_CACHE="${TRUST_CACHE:-$HOME_LOCAL/v7-runtime/EFI/UniXNU/Payloads/kernel.macho.trustcache}"
fi

export PATH="$CLT/bin:$HOME_LOCAL/bin:$LLVM:$HOME_LOCAL/tools/sysroot/usr/bin:$PATH"
export LC_ALL=C
export ZERO_AR_DATE=1
export CLT_PREFIX="$CLT"
export XCTOOLCHAIN_PREFIX="$CLT"
export XNU_TOOLCHAIN_BIN="$CLT/bin $HOME_LOCAL/bin $LLVM"
export UNIXNU_SDKROOT="$HOME_LOCAL/kernel-seed/iphoneos-sdk"
export UNIXNU_MACOS_SDKROOT="$HOME_LOCAL/sdk/MacOSX.sdk"
export UNIXNU_PLATFORM_PATH="$HOME_LOCAL/kernel-seed"
export CROSS_CLANG="$HOME_LOCAL/toolchain/llvm/bin/clang"
export DARWIN_TRIPLE="arm64e-apple-ios27.0"
export UNIXNU_XNU_ARCH="arm64e"
export UNIXNU_IOS_VERSION="27.0"
export UNIXNU_XNU_TARGET="macosx"
export UNIXNU_IPSW_BUILD="26C5035r"
export UNIXNU_KERNELCACHE="$HOME_LOCAL/kernel-seed/runtime-cache/ipsw-small/kernelcache.decompressed"
export CCC_OVERRIDE_OPTIONS='# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global'
export HTTP_PROXY="${HTTP_PROXY:-http://127.0.0.1:7897}"
export HTTPS_PROXY="${HTTPS_PROXY:-http://127.0.0.1:7897}"

echo "[1/6] Refreshing tree scripts & verifying RootLayout.h targets macos..."
python3 - <<'PY'
import sys, types
sys.path.insert(0, '/home/Tony/unixnu-local/src/UniXNU-clean/scripts')
from unixnu import feeds, tree as unixnu_tree
from unixnu.config import Context, LOCAL_KINDS
args = types.SimpleNamespace(
    command='status', config=None, device='/home/Tony/unixnu-local/src/UniXNU-sheng', os='macos-27.3-26C5035r',
    out=None, jobs=8, local=None, uefi='/home/Tony/unixnu-local/src/uefi-sheng',
    clang_bin=None, edk2=None, kernel_sdk=None, kernel_tools=None, kernelcache=None,
    skip_prelink=False, skip_preflight=False, kernel=None, kernel_arg=None, boot_menu_theme=None,
    trust_cache=None, owner_trust_cache=None, skip_setup=False, data_ramdisk=None, init_data=False,
    gpu_addon=None, unique_chip_id='a3f81c42', ipsw=None, dry_run=False, object=[], target=None,
    local_module=[], defconfig='sheng_macos_defconfig'
)
for k in LOCAL_KINDS:
    setattr(args, f'local_{k}', None)
ctx = Context(args)
feeds.resolve(ctx)
bases = [ctx.root] + ([ctx.soc.path] if ctx.soc else []) + [ctx.device]
for base in bases:
    if (base / 'scripts').is_dir():
        unixnu_tree._copy_scripts(base / 'scripts', ctx.tree / 'scripts')
layout = (ctx.tree / 'drivers/ShengUfs/RootLayout.h').read_text()
if 'static const char wanted[] = "macos";' not in layout:
    raise SystemExit('FATAL: RootLayout.h does not target macos!')
print('PASS: scripts synced and RootLayout.h targets macos')
PY

echo "[2/6] Building storage headers & kernel archives..."
python3 - <<'PY'
import os, sys, types, subprocess
sys.path.insert(0, '/home/Tony/unixnu-local/src/UniXNU-clean/scripts')
from unixnu import kernel, feeds
from unixnu.config import Context, LOCAL_KINDS
args = types.SimpleNamespace(
    command='build', config=None, device='/home/Tony/unixnu-local/src/UniXNU-sheng', os='macos-27.3-26C5035r',
    out=None, jobs=8, local=None, uefi='/home/Tony/unixnu-local/src/uefi-sheng',
    clang_bin=None, edk2=None, kernel_sdk=None, kernel_tools=None,
    kernelcache='/home/Tony/unixnu-local/kernel-seed/runtime-cache/ipsw-small/kernelcache.decompressed',
    skip_prelink=False, skip_preflight=False, kernel=None, kernel_arg=None, boot_menu_theme=None,
    trust_cache=None, owner_trust_cache=os.environ['TRUST_CACHE'],
    skip_setup=False, data_ramdisk='/home/Tony/unixnu-local/v7-runtime/EFI/UniXNU/Payloads/scratch-data.img',
    init_data=False, gpu_addon=os.environ['GPU_ADDON'],
    unique_chip_id='a3f81c42', ipsw=None, dry_run=False, object=[], target=None,
    local_module=[], defconfig='sheng_macos_defconfig'
)
for k in LOCAL_KINDS:
    setattr(args, f'local_{k}', None)
ctx = Context(args)
ctx.modules = feeds.resolve(ctx)
env = dict(os.environ)
env.update(kernel.xnu_env(ctx))
env.update(kernel.version_env(ctx.modules, ctx))
subprocess.run(['python3', str(ctx.tree / 'scripts/prepare-storage-headers.py')], cwd=ctx.tree, env=env, check=True)
kernel.build_archives(ctx, env)
PY

echo "[3/6] Verifying archive gates..."
python3 - <<'PY'
import subprocess
from pathlib import Path
o = '/home/Tony/unixnu-local/src/UniXNU-clean/out/sheng/macos-27.3-26C5035r/sheng_macos/tree/build/sheng-source-storage/NativeUfs.late.o'
dis = subprocess.check_output(['/home/Tony/unixnu-local/tools/llvm/bin/llvm-objdump', '-d', o], text=True)
start = dis.index('findRootLayout')
end = dis.find('\n\n', start)
body = dis[start:end] if end != -1 else dis[start:start+8000]
for hx in ('#0x6d', '#0x61', '#0x63', '#0x6f', '#0x73'):
    if hx not in body:
        raise SystemExit(f'FATAL: NativeUfs findRootLayout missing macos compare {hx}')
print('PASS: NativeUfs.late.o findRootLayout compares against m-a-c-o-s')
PY
python3 - "$LLVM" "$TREE" <<'PYGATE'
import subprocess, sys
llvm, tree = sys.argv[1], sys.argv[2]
def must_contain(cmd, needle):
    out = subprocess.check_output(cmd, text=True)
    if needle not in out:
        raise SystemExit(f"FATAL: missing {needle!r} in {' '.join(cmd)}")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "smc-standin=1")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "cs-native4k-skip=1")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "thermal-level=1")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.photoanalysisd")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "AppleSMC")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "__GLOBAL__sub_I_SmcStandIn.cpp")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "AppleSMCClient")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/board/ethernet/ShengEthernet.late.o"], "IOBuiltin")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/NativeLegacyDisplay.late.o"], "IOMFBSupportsICC")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "disabled.501.plist")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "sheng_deny_exec_path")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "SmcStandIn: published AppleSMC MSHP=1 (type-1 AppleSMCClient)")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/adreno740/libAdreno740.a"], "native_adreno_import_maint")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/software-aes/NativeAES.o"], "UniXNU software AES key 0x89c")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.spotlightknowledged.updater")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/adreno740/libAdreno740.a"], "vendor-id")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/adreno740/libAdreno740.a"], "device-id")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.locationd")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "native_adreno_published_service")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "VTDecoderCapabilities")
if "SiriInference.framework/Support/siriinferenced" in subprocess.check_output([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], text=True):
    raise SystemExit("FATAL: BootWatchdogPolicy.o still has broken siriinferenced deny path")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/adreno740/libAdreno740.a"], "iconservicesage")
if "WallpaperAerials" in subprocess.check_output([f"{llvm}/llvm-strings", f"{tree}/build/adreno740/libAdreno740.a"], text=True):
    raise SystemExit("FATAL: libAdreno740.a still has stale WallpaperAerials allowlist")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.AppSSODaemon")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.AppSSOAgent")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.CoreLocationAgent")
if "/usr/libexec/locationd" in subprocess.check_output([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], text=True):
    raise SystemExit("FATAL: BootWatchdogPolicy.o must NOT deny /usr/libexec/locationd (deadlocks WiFiAgent/ControlCenter)")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "sheng sleep: woke (%s)")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/board/GpuPowerProbe.o"], "sheng_gpu_state")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "_native_legacy_surface_lookup")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "vt: v22 paravirt ready")
if "WallpaperAerialsExtension" in subprocess.check_output([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], text=True):
    raise SystemExit("FATAL: BootWatchdogPolicy.o still has WallpaperAerialsExtension in deny-exec")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/adreno740/libAdreno740.a"], "native-adreno: clientClose deferred orphan")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/adreno740/libAdreno740.a"], "native-adreno: browser mount")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "com.unixnu.videodecoder.iris.vp9")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "NativeSandboxGrantProcess")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/adreno740/libAdreno740.a"], "importSurface")
def must_not_contain(cmd, needle):
    out = subprocess.check_output(cmd, text=True)
    if needle in out:
        raise SystemExit(f"FATAL: forbidden {needle!r} present in {' '.join(cmd)}")
must_not_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/adreno740/libAdreno740.a"], "native_adreno_fences_high_ring")
must_not_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/adreno740/libAdreno740.a"], "beginMapPublish")
must_not_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/NativeRamBlock.late.o"], "ramblock-io")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/board/GpuPowerProbe.o"], "sheng_boot_diag")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "com.apple.WebKi")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "VTDecoderXPCSer")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.security.xprotectd")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "com.apple.routined")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/native-legacy-display/libNativeLegacyDisplay.late.a"], "sheng_cpufreq_boost_exec")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/sheng-source-storage/libShengSourceStorage.a"], "sheng_scm_lock")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/sheng-source-storage/libShengSourceStorage.a"], "sheng_spmi_lock")
must_contain([f"{llvm}/llvm-nm", "--defined-only", f"{tree}/build/sheng-source-storage/libShengSourceStorage.a"], "sm8550_rpmh_drv2_lock")
must_contain([f"{llvm}/llvm-strings", f"{tree}/build/sheng-source-storage/BootWatchdogPolicy.o"], "vm_compression_limit=1572864")
PYGATE
echo "PASS: archive gates OK"

echo "[4/6] Relinking native kernel and sealing..."
python3 - <<'PY'
import shlex, subprocess
from pathlib import Path
obj = Path('/home/Tony/unixnu-local/src/UniXNU-clean/out/sheng/macos-27.3-26C5035r/sheng_macos/tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837')
link_dir = obj / 'mach.development.bcm2837.link'
drop = {'-Wl,-rename_segment,__LASTDATA_CONST,__LAST', '-lcc_kext'}
args = [t for t in shlex.split((link_dir / 'mach.development.bcm2837.linkarguments').read_text()) if t not in drop]
archives = shlex.split((link_dir / 'mach.development.bcm2837.linkarchives').read_text())
extra_only = [
    '-Wl,-add_split_seg_info', '-Wl,-kernel',
    f'-Wl,-alias_list,{obj / "all-alias.exp"}',
    f'-Wl,-sectcreate,__LINKINFO,__symbolsets,{obj / "symbolsets.plist"}',
    '-Wl,-segprot,__LINKINFO,r--,r--',
]
out = obj / 'mach.development.bcm2837.unstripped.noctf'
cmd = [
    '/home/Tony/unixnu-local/toolchain/CommandLineTools/usr/bin/clang++',
    *args, *extra_only,
    '-Xlinker', '-filelist', '-Xlinker', str(obj / 'link.filelist'),
    str(obj / 'version.o'), str(obj / 'lastkerneldataconst.o'), str(obj / 'lastkernelconstructor.o'),
    '-o', str(out), *archives, '-Xlinker', '-lcc_kext',
]
subprocess.run(cmd, cwd=obj, check=True)
PY
cp -f "$OBJ/mach.development.bcm2837.unstripped.noctf" "$OBJ/mach.development.bcm2837.unstripped"
python3 "$TREE/scripts/seal-source-crypto-kernel.py" "$OBJ/mach.development.bcm2837.unstripped"

echo "[5/6] Prelinking, sealing kernel.macho, packing payload & boot.img..."
python3 - "$TAG" <<'PY'
import os, shutil, subprocess, sys, types
from pathlib import Path
sys.path.insert(0, '/home/Tony/unixnu-local/src/UniXNU-clean/scripts')
from unixnu import kernel, feeds, payload, bootimg
from unixnu.config import Context, LOCAL_KINDS
tag = sys.argv[1]
args = types.SimpleNamespace(
    command='build', config=None, device='/home/Tony/unixnu-local/src/UniXNU-sheng', os='macos-27.3-26C5035r',
    out=None, jobs=8, local=None, uefi='/home/Tony/unixnu-local/src/uefi-sheng',
    clang_bin=None, edk2=None, kernel_sdk=None, kernel_tools=None,
    kernelcache='/home/Tony/unixnu-local/kernel-seed/runtime-cache/ipsw-small/kernelcache.decompressed',
    skip_prelink=False, skip_preflight=False, kernel=None, kernel_arg=None, boot_menu_theme=None,
    trust_cache=None, owner_trust_cache=os.environ['TRUST_CACHE'],
    skip_setup=False, data_ramdisk='/home/Tony/unixnu-local/v7-runtime/EFI/UniXNU/Payloads/scratch-data.img',
    init_data=False, gpu_addon=os.environ['GPU_ADDON'],
    unique_chip_id='a3f81c42', ipsw=None, dry_run=False, object=[], target=None,
    local_module=[], defconfig='sheng_macos_defconfig'
)
for k in LOCAL_KINDS:
    setattr(args, f'local_{k}', None)
ctx = Context(args)
ctx.modules = feeds.resolve(ctx)
ctx.uefi = Path('/home/Tony/unixnu-local/src/uefi-sheng')
kmacho = kernel.prelink(ctx)
subprocess.run(['python3', str(ctx.tree / 'scripts/seal-source-crypto-kernel.py'), str(kmacho)], cwd=ctx.tree, check=True)
pimg = payload.build(ctx)
bimg = bootimg.build(
    ctx, uefi=ctx.uefi,
    fd=Path('/home/Tony/unixnu-local/kernel-seed/SILICIUM_UEFI.fd'),
    dtb=ctx.tree / 'build/sheng/sheng.dtb', ramdisk=pimg,
)
out_img = Path(f"/home/Tony/unixnu-local/out/boot-12g-8pro-{tag}.img")
shutil.copyfile(bimg, out_img)
print('Published:', out_img, out_img.stat().st_size)
PY

echo "[6/6] Running final boot.img / ADT / unixnu.toml gates..."
python3 - "$OUT_IMG" "$WORK/payload/payload.img" "$TAG" "$GPU_ADDON" "$TRUST_CACHE" <<'PY'
import hashlib, struct, subprocess, sys, tempfile
from pathlib import Path

out_img = Path(sys.argv[1])
pimg = Path(sys.argv[2])
size = out_img.stat().st_size
if size > 202375168:
    raise SystemExit(f'FATAL: {out_img} size {size} exceeds 202375168')

with tempfile.TemporaryDirectory() as d:
    toml_p = Path(d) / 'unixnu.toml'
    adt_p = Path(d) / 'kernel.macho.adt'
    subprocess.run(['mcopy', '-i', str(pimg), '::/EFI/UniXNU/unixnu.toml', str(toml_p)], check=True)
    subprocess.run(['mcopy', '-i', str(pimg), '::/EFI/UniXNU/Payloads/kernel.macho.adt', str(adt_p)], check=True)
    toml_text = toml_p.read_text()
    xnu_block = toml_text.split('[[entry]]')[1]
    if 'data-reset=' in xnu_block:
        raise SystemExit('FATAL: default xnu entry has data-reset!')
    for req in ('enable-jobs=com.openssh.sshd', 'ci-mps=0', 'platform-sleep=1', 'fb-half=2'):
        if req not in xnu_block:
            raise SystemExit(f'FATAL: missing {req} in default xnu entry')
    if 'sheng-metal-import-mib=' in xnu_block:
        raise SystemExit('FATAL: global sheng-metal-import-mib= must be removed so per-process 96/64/16 MiB caps apply')
    for line in xnu_block.splitlines():
        if line.startswith('args = '):
            val = line.split('"', 1)[1].rsplit('"', 1)[0]
            print(f'GATE: default xnu args len={len(val)}')
            if len(val) >= 1000:
                raise SystemExit(f'FATAL: default xnu args len {len(val)} >= 1000')

    adt = adt_p.read_bytes()
    def parse(buf, off=0, prefix=''):
        np, nc = struct.unpack_from('<II', buf, off)
        off += 8
        props = {}
        for _ in range(np):
            name = buf[off:off+32].split(b'\0', 1)[0].decode('latin1')
            sz = struct.unpack_from('<I', buf, off+32)[0] & 0x7fffffff
            props[name] = buf[off+36:off+36+sz]
            off += 36 + ((sz + 3) & ~3)
        path = f'{prefix}/{props.get("name", b"?").rstrip(b"\0").decode("latin1")}'
        out = {path: props}
        for _ in range(nc):
            ch, off = parse(buf, off, path)
            out.update(ch)
        return out, off

    nodes, _ = parse(adt)
    root = nodes['/device-tree']
    chosen = nodes['/device-tree/chosen']
    sn = root.get('serial-number', b'').rstrip(b'\0').decode('latin1')
    ecid = chosen.get('unique-chip-id', b'').hex()
    mem_sz = struct.unpack('<Q', chosen['darwinboot-memory-size'])[0]
    print(f'GATE: size={size}, serial-number={sn!r}, ecid={ecid}, darwinboot-memory-size={hex(mem_sz)}')
    if sys.argv[3] in ('v8', 'v9', 'v10', 'v11', 'v12', 'v13', 'v14', 'v15', 'v16', 'v17', 'v18', 'v19', 'v20', 'v21', 'v22', 'v23', 'v24', 'v25', 'v26', 'v27', 'v28', 'v29') and sn != 'H4K9M2P7X3':
        raise SystemExit(f'FATAL: unexpected serial-number {sn!r}')
    tf = chosen.get('text-fixups', b'')
    for needle in (b'Storage,13b760,3e230194,000080d2', b'Storage,13bef8,58210194,000080d2', b'Storage,13ce40,861d0194,000080d2', b'Storage,13dc90,f2190194,000080d2', b'Storage,2348c0,24190194,000080d2', b'Storage,23500c,51170194,000080d2', b'Storage,235ee4,9b130194,000080d2', b'Storage,236cc4,23100194,000080d2'):
        if needle not in tf:
            raise SystemExit(f'FATAL: missing {needle!r} in ADT /chosen/text-fixups')
    if ecid != '421cf8a300000000':
        raise SystemExit(f'FATAL: unexpected ECID {ecid}')
    if mem_sz != 0x280000000:
        raise SystemExit(f'FATAL: unexpected darwinboot-memory-size {hex(mem_sz)}')
    wifi_mac = chosen.get('mac-address-wifi0', b'')
    print(f'GATE: mac-address-wifi0={wifi_mac.hex()}')
    if wifi_mac != bytes.fromhex('6e866d4d28c4'):
        raise SystemExit(f'FATAL: unexpected mac-address-wifi0 {wifi_mac!r}')
    gpu_p = Path(d) / 'kernel.macho.gpuaddon'
    tc_p = Path(d) / 'kernel.macho.trustcache'
    subprocess.run(['mcopy', '-i', str(pimg), '::/EFI/UniXNU/Payloads/kernel.macho.gpuaddon', str(gpu_p)], check=True)
    subprocess.run(['mcopy', '-i', str(pimg), '::/EFI/UniXNU/Payloads/kernel.macho.trustcache', str(tc_p)], check=True)
    exp_gpu = hashlib.sha256(Path(sys.argv[4]).read_bytes()).hexdigest()
    exp_tc = hashlib.sha256(Path(sys.argv[5]).read_bytes()).hexdigest()
    got_gpu = hashlib.sha256(gpu_p.read_bytes()).hexdigest()
    got_tc = hashlib.sha256(tc_p.read_bytes()).hexdigest()
    print(f'GATE: payload gpuaddon={got_gpu[:16]} trustcache={got_tc[:16]}')
    if got_gpu != exp_gpu or got_tc != exp_tc:
        raise SystemExit('FATAL: payload gpuaddon/trustcache SHA-256 mismatch!')
    if sys.argv[3] in ('v15', 'v16', 'v17', 'v18', 'v19', 'v20', 'v21', 'v22', 'v23', 'v24', 'v25', 'v26', 'v27', 'v28', 'v29'):
        tag_dir = Path(f'/home/Tony/unixnu-local/{sys.argv[3]}')
        exp_tag_gpu = hashlib.sha256((tag_dir / 'kernel.macho.gpuaddon').read_bytes()).hexdigest()
        exp_tag_tc = hashlib.sha256((tag_dir / 'kernel.macho.trustcache').read_bytes()).hexdigest()
        if got_gpu != exp_tag_gpu or got_tc != exp_tag_tc:
            raise SystemExit(f'FATAL: {sys.argv[3]} built with stale gpuaddon/trustcache!')
PY
sha256sum "$OUT_IMG"
