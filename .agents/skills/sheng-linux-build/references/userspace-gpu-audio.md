# Userspace GPU (Turnip + Rust Bridge + Metal) & Audio Build Reference (Linux)

Verified zero-Xcode Linux recipes used to build `v5`–`v29` on Debian 13 `aarch64` (portable to `x86_64` Linux).

---

## 1. Mesa Turnip (`libvulkan_freedreno.dylib`)

### 1.1 Meson Cross-File (`mesa-macos27.cross`)

```ini
[binaries]
c = '/home/Tony/unixnu-local/bin/darwin-cc'
cpp = '/home/Tony/unixnu-local/bin/darwin-cxx'
objc = '/home/Tony/unixnu-local/bin/darwin-cc'
ar = '/home/Tony/unixnu-local/bin/llvm-ar'
strip = '/home/Tony/unixnu-local/bin/llvm-strip'
pkg-config = '/bin/false'

[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'

[properties]
needs_exe_wrapper = true

[built-in options]
c_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '/home/Tony/unixnu-local/sdk/MacOSX.sdk', '-fstack-protector-strong']
cpp_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '/home/Tony/unixnu-local/sdk/MacOSX.sdk', '-fstack-protector-strong']
objc_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '/home/Tony/unixnu-local/sdk/MacOSX.sdk', '-fstack-protector-strong']
c_link_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '/home/Tony/unixnu-local/sdk/MacOSX.sdk', '-fstack-protector-strong']
cpp_link_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '/home/Tony/unixnu-local/sdk/MacOSX.sdk', '-fstack-protector-strong']
objc_link_args = ['-target', 'arm64e-apple-macos27.0', '-isysroot', '/home/Tony/unixnu-local/sdk/MacOSX.sdk', '-fstack-protector-strong']
```

### 1.2 Initial Meson Setup & Incremental Rebuild

```bash
# Initial configure (once)
meson setup "$UNIXNU_LOCAL/v9/mesa-build" "$UNIXNU_LOCAL/v9/mesa-work" \
  --cross-file="$UNIXNU_LOCAL/v9/mesa-macos27.cross" \
  -Dgallium-drivers= -Dvulkan-drivers=freedreno -Dfreedreno-kmds=darwin \
  -Dtu-darwin-abi-dir="$UNIXNU_LOCAL/src/UniXNU-clean/drivers/Adreno740" \
  -Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled \
  -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled \
  -Dshared-glapi=disabled -Dxmlconfig=disabled -Dshader-cache=enabled \
  -Dtools= -Dbuild-tests=false -Dvideo-codecs= -Dvulkan-layers= \
  -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
  -Dexpat=disabled -Dzstd=disabled -Dbuildtype=release -Db_ndebug=true \
  -Dwrap_mode=nodownload

# Incremental rebuild (~10-30s)
ninja -C "$UNIXNU_LOCAL/v9/mesa-build" src/freedreno/vulkan/libvulkan_freedreno.dylib
```

### 1.3 Post-Link Strip, Weak-Import Self-Bind & 4K Sign

```bash
cp "$UNIXNU_LOCAL/v9/mesa-build/src/freedreno/vulkan/libvulkan_freedreno.dylib" "$TAG_DIR/build/libvulkan_freedreno.dylib"
chmod 755 "$TAG_DIR/build/libvulkan_freedreno.dylib"
"$UNIXNU_LOCAL/bin/llvm-strip" -x "$TAG_DIR/build/libvulkan_freedreno.dylib"
python3 "$ROOT/scripts/macho-self-bind-weak-imports.py" "$TAG_DIR/build/libvulkan_freedreno.dylib"
python3 "$SKILL_DIR/scripts/sign_macho_4k.py" \
  --identifier org.blu-sharky.turnip \
  "$TAG_DIR/build/libvulkan_freedreno.dylib" | tee "$TAG_DIR/vulkan-cdhash.txt"
```

---

## 2. Rust `metal2vulkan` Bridge (`libadreno_metal_bridge.a`)

Only rebuild when `drivers/AdrenoMetal/bridge/*.rs` or `metal2vulkan` patches change:

```bash
export PATH="$HOME/.cargo/bin:$UNIXNU_LOCAL/bin:$PATH"
export RUSTC_BOOTSTRAP=1
export MACOSX_DEPLOYMENT_TARGET=27.0
python3 "$ROOT/scripts/build-adreno-metal-bridge.py" --target macos27
```

Output:
- `$ROOT/build/adreno-metal-bridge/macos27/libadreno_metal_bridge.a`
- `$ROOT/build/adreno-metal-bridge/macos27/libadreno_metal_bridge.a.json` (contains `identity.runtime` used in `gpu-build.json`)

---

## 3. `NativeAdrenoMetal.bundle` (PAC Rewrite + `gpu-build.json` + `CodeResources` + 4K Sign)

```bash
# 3.1 Rename PAC-crossing symbols in the Rust archive
"$UNIXNU_LOCAL/bin/llvm-objcopy" \
  --redefine-sym=_pthread_create=_nmb_pac_pthread_create \
  --redefine-sym=__tlv_atexit=_nmb_pac_tlv_atexit \
  --redefine-sym=_atexit=_nmb_pac_atexit \
  --redefine-sym=___cxa_atexit=_nmb_pac_cxa_atexit \
  --redefine-sym=__dyld_register_func_for_add_image=_nmb_pac_dyld_register_func_for_add_image \
  --redefine-sym=__Unwind_Backtrace=_nmb_pac_Unwind_Backtrace \
  --redefine-sym=_dlsym=_nmb_pac_dlsym \
  "$BRIDGE_A" "$TAG_DIR/build/libadreno_metal_bridge_pac.a"

# 3.2 Compile RustPacBoundary.c
"$UNIXNU_LOCAL/bin/darwin-cc" \
  -O2 -g -Wall -Wextra -Werror -fstack-protector-strong \
  -std=c11 -I "$ROOT/.cache/mesa-work/include" \
  -c "$ROOT/drivers/AdrenoMetal/bridge/RustPacBoundary.c" \
  -o "$TAG_DIR/build/RustPacBoundary.o"

# 3.3 Compile & link Objective-C++ NativeAdrenoMetal bundle (emit .map for PAC rewrite)
"$UNIXNU_LOCAL/bin/darwin-cxx" \
  -O2 -g -Wall -Wextra -Werror -fstack-protector-strong \
  -DNATIVE_METAL_BUILD_ID="\"$BUILD_ID\"" \
  -std=c++17 -fobjc-arc -Wno-deprecated-declarations -bundle \
  -I "$ROOT/drivers/Adreno740" \
  -I "$ROOT/kits/AdrenoPM4" \
  -I "$ROOT/.cache/mesa-work/include" \
  -I "$ROOT/build/turnip-smoke" \
  -x objective-c++ \
  "$ROOT/drivers/AdrenoMetal/NativeAdrenoMetalPlugin.mm" \
  "$ROOT/drivers/AdrenoMetal/NativeBridgeMetalFrontend.mm" \
  "$ROOT/drivers/AdrenoMetal/abort_reporter.mm" \
  -x none "$V5/build/AdrenoPM4.o" "$TAG_DIR/build/libadreno_metal_bridge_pac.a" "$TAG_DIR/build/RustPacBoundary.o" \
  -Wl,-map,"$TAG_DIR/build/NativeAdrenoMetal.map" -Wl,-dead_strip \
  -lobjc -framework Foundation -framework Metal -framework IOSurface \
  -F "$SDK/System/Library/PrivateFrameworks" -framework IOGPU -framework IOKit \
  -o "$TAG_DIR/build/NativeAdrenoMetal.unstripped"

# 3.4 Rewrite Rust PAC call sites & strip
python3 "$ROOT/scripts/rust-pac-rewrite.py" \
  "$TAG_DIR/build/NativeAdrenoMetal.unstripped" \
  "$TAG_DIR/build/NativeAdrenoMetal.map" \
  libadreno_metal_bridge_pac.a

cp "$TAG_DIR/build/NativeAdrenoMetal.unstripped" "$TAG_DIR/build/NativeAdrenoMetal"
"$UNIXNU_LOCAL/bin/llvm-strip" -x "$TAG_DIR/build/NativeAdrenoMetal"
```

### 3.5 Update `gpu-build.json`, `CodeResources` & 4K Sign

Before signing `NativeAdrenoMetal`:
1. Compute `turnip_uuid` from `LC_UUID` (`cmd == 0x1B`) of `libvulkan_freedreno.dylib`.
2. Update `Contents/Resources/gpu-build.json`:
   - `runtime = bridge_meta['identity']['runtime']`
   - `turnip_uuid = turnip_uuid`
   - `cache_build = f"{runtime}-{turnip_uuid}"`
   - `metal_source_sha256 = BUILD_ID`
3. Update `Contents/_CodeSignature/CodeResources` plist:
   - `files['Resources/gpu-build.json'] = sha1(gpu_build_bytes)`
   - `files2['Resources/gpu-build.json'] = {'hash2': sha256(gpu_build_bytes)}`
   - `files2['MacOS/libvulkan_freedreno.dylib'] = {'cdhash': bytes.fromhex(vulkan_cd), 'requirement': f'cdhash H"{vulkan_cd}"'}`
4. 4K-sign `NativeAdrenoMetal` with `--info-plist` and `--code-resources`:
   ```bash
   python3 "$SKILL_DIR/scripts/sign_macho_4k.py" \
     --identifier org.blu-sharky.NativeAdrenoMetal \
     --info-plist "$BUNDLE/Contents/Info.plist" \
     --code-resources "$BUNDLE/Contents/_CodeSignature/CodeResources" \
     "$BUNDLE/Contents/MacOS/NativeAdrenoMetal" | tee "$TAG_DIR/metal-cdhash.txt"
   ```

---

## 4. `ShengAudio.driver` (HAL Plugin)

```bash
mkdir -p "$TAG_DIR/build/ca-hdrs/CoreAudio"
for h in AudioServerPlugIn.h AudioHardwareBase.h AudioHardware.h; do
  ln -sf "$SDK/System/Library/Frameworks/CoreAudio.framework/Headers/$h" "$TAG_DIR/build/ca-hdrs/CoreAudio/"
done

"$UNIXNU_LOCAL/bin/darwin-cc" \
  -O2 -g0 -Wall -Wextra -Werror -bundle -fvisibility=hidden \
  -I "$TAG_DIR/build/ca-hdrs" -I "$SHENG/package" \
  -framework CoreFoundation -framework IOKit \
  "$SHENG/hal/ShengAudioPlugIn.c" \
  -o "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio"

"$UNIXNU_LOCAL/bin/llvm-strip" -x "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio"
chmod 755 "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio"

python3 "$SKILL_DIR/scripts/sign_macho_4k.py" \
  --identifier org.unixnu.sheng.audio \
  --info-plist "$AUDIO_BUNDLE/Contents/Info.plist" \
  --code-resources "$AUDIO_BUNDLE/Contents/_CodeSignature/CodeResources" \
  "$AUDIO_BUNDLE/Contents/MacOS/ShengAudio" | tee "$TAG_DIR/audio-cdhash.txt"
```

---

## 5. Repacking `NGPUADD2` (`kernel.macho.gpuaddon`) & `kernel.macho.trustcache`

`kernel.macho.gpuaddon` binary layout (little-endian):
- Header (24 bytes): `magic = b"NGPUADD2"`, `u32 count`, `u32 zero = 0`, `u64 total_bytes`
- Per entry (each field 8-byte zero-padded):
  - `u32 path_len` (NUL-terminated, `<= 160`), `u32 mode` (`0o755` / `0o644`), `u64 raw_size`, `u64 comp_size`
  - `pad8(path + b"\0")`
  - `pad8(zlib.compress(raw, 9))`

**Mandatory preservation rule**: Always read a known-good baseline `kernel.macho.gpuaddon`, replace ONLY the paths you rebuilt (`NativeAdrenoMetal`, `libvulkan_freedreno.dylib`, `gpu-build.json`, `CodeResources`, `ShengAudio`), verify SHA-256 of EVERY untouched entry (Wi-Fi, Bluetooth, Video firmware, launchd plists), and append every new 40-hex CDHash to `kernel.macho.trustcache`:

```bash
python3 "$ROOT/scripts/trust-append-module.py" \
  "$BASE_TRUSTCACHE" "$TAG_DIR/kernel.macho.trustcache" \
  "$METAL_CDHASH" "$VULKAN_CDHASH" "$AUDIO_CDHASH"
```
