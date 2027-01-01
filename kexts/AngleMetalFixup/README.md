# AngleMetalFixup

Standalone Lilu kernel extension, compiled userspace Metal compatibility library, and Mach-O driver linker for enabling ANGLE Metal in browsers on legacy `MTLGPUFamilyMac1` Intel and NVIDIA Kepler Macs running macOS 12 through macOS 26.

## Architecture

This project replaces in-memory `cs_validate_page` machine-code caves with three separated components sharing a single C11 policy module (`common/angle_policy.{h,c}`):

1. `AngleMetalFixup.kext` (`kext/`): Lilu plugin that routes `_mac_iokit_check_get_property` to return `EPERM` when matched browser processes query `IOPlatformExpertDevice:model`, preventing ANGLE's pre-2016 SMBIOS blacklist from disabling Metal. Stays completely dormant (installs no kernel hooks) on Apple T2 hardware (`bridge-model`, T2 board-IDs, and T2 SMBIOS models) and on any non-blacklisted 2016+ or unrecognized SMBIOS model.
2. `libAngleMetalCompat.dylib` (`compat/`): Compiled Objective-C/C userspace library linking only `libobjc.A.dylib` and `libSystem.B.dylib`. Installed at a sandbox-readable system path (`/System/Library/PrivateFrameworks/libAngleMetalCompat.dylib` by default) and loaded lazily via `LC_LOAD_WEAK_DYLIB` from target `MTLGPUFamilyMac1` Metal drivers.
   - No-ops immediately outside matched browser renderer/GPU processes (`WindowServer`, `Safari` UI, `Google Chrome` main process, and system daemons are untouched).
   - Sets default `ANGLE_FEATURE_OVERRIDES_DISABLED` with `overwrite = 0` so user environment overrides take precedence, without forcing `ANGLE_FEATURE_OVERRIDES_ENABLED`.
   - Swizzles `-[_MTLDevice supportsFamily:]` per device instance so dual-GPU hosts never race or interfere with native `MTLGPUFamilyMac2` GPUs, and classifies the caller image of `__builtin_return_address(0)` (cached per call site in a lock-free table invalidated on dyld image removal) so only ANGLE/WebCore/Chromium/QtWebEngine caller images observe `MTLGPUFamilyMac2` (excluding Apple system frameworks, `WebGPU.framework`, and Firefox `XUL`).
   - Swizzles `-[_MTLDevice newLibraryWithSource:options:error:]` and `-[_MTLDevice newLibraryWithSource:options:completionHandler:]` via a pure-C11 MSL rewriter (`common/angle_shader.{h,c}`) for non-native-Mac2 Mac1 devices only: replaces `unpack_snorm4x8_to_float` / `unpack_unorm4x8_to_float` with bitwise helpers on Intel Mac1 (`libIGIL-Metal.dylib`) to fix Haswell blank WebGL vertex-shader draws, strips `[[max_total_threads_per_threadgroup(N)]]` attributes rejected by Monterey `GPUCompiler` `3802` on Intel Mac1 and Kepler, and sanitizes 3802-incompatible `MTLCompileOptions` on a non-mutated copy (clamping `languageVersion > 3.1` to `3.1` and clearing `maxTotalThreadsPerThreadgroup` / `requiredThreadsPerThreadgroup` on Mac1 devices while leaving native `MTLGPUFamilyMac2` GPUs untouched).
   - Adds fallback `MTLCompileOptionsInternal` macOS 13–15 properties (`mathMode`, `mathFloatingPointFunctions`, `optimizationLevel`, `maxTotalThreadsPerThreadgroup`, `enableLogging`, `allowReferencingUndefinedSymbols`, `compileSymbolVisibility`, and `requiredThreadsPerThreadgroup`) with ABI-exact x86_64 encodings only when absent (for legacy `12.5` / `13.2.1` `MetalOld.dylib` on macOS 14–15+).
3. `angle-metal-link` (`tools/`): Mach-O CLI utility that attaches, removes, or inspects an `LC_LOAD_WEAK_DYLIB` entry in existing Mach-O header slack without shifting segments, sections, or offsets, then atomically re-signs the binary ad-hoc with `codesign`.

## Boot Arguments and Environment Controls

Kernel boot arguments (`AngleMetalFixup.kext`):
- `-angleoff`: disable `AngleMetalFixup.kext`.
- `-angledbg`: log milestone diagnostics for gated `IOPlatformExpertDevice:model` queries (also enabled by `-liludbgall`).
- `-anglebeta`: allow loading on macOS releases newer than macOS 26 (Tahoe).
- `-angle-nomodel`: load without routing `_mac_iokit_check_get_property`.

Userspace environment variables (`libAngleMetalCompat.dylib`):
- `ANGLE_METAL_COMPAT_DISABLE=1`: skip constructor setup.
- `ANGLE_METAL_COMPAT_DEBUG=1`: log milestone `supportsFamily:Mac2` allow/deny and shader rewrite decisions to `stderr`.

## Installing and Testing (Prebuilt Release / RC)

1. Download `AngleMetalFixup-<version>-Release.zip` (or `-Debug.zip` with `-angledbg` / `-liludbgall`) and `SHA256SUMS.txt` from the GitHub release page, then verify the checksum:

```sh
shasum -a 256 -c SHA256SUMS.txt --ignore-missing
```

2. Unzip the archive and test the kernel extension on a spare USB EFI (or your OpenCore ESP):
   - Copy `AngleMetalFixup.kext` into `EFI/OC/Kexts/`.
   - If upgrading an existing `AngleMetalFixup.kext`, replacing the bundle in place requires no `config.plist` changes. Otherwise add a `Kernel -> Add` entry after `Lilu.kext` (`BundlePath = AngleMetalFixup.kext`, `ExecutablePath = Contents/MacOS/AngleMetalFixup`, `PlistPath = Contents/Info.plist`, `MinKernel = 21.0.0`, `Enabled = true`) and validate with `ocvalidate`.
3. Boot macOS and verify the kext is loaded and gated cleanly:

```sh
kextstat | grep -iE 'Lilu|AngleMetalFixup'
log show --last 5m --predicate 'eventMessage CONTAINS "AngleMetalFixup"' --style compact
```

4. Verify browser ANGLE Metal rendering:
   - Open Chrome (`chrome://gpu`) or Safari WebGL and confirm the Metal renderer is active on your Intel Mac1 / NVIDIA Kepler GPU, then test WebGL and WebGPU workloads.
   - Note on `libAngleMetalCompat.dylib`: standalone RC archives ship `libAngleMetalCompat.dylib` ad-hoc signed (`codesign -s -`). For system-wide driver loading on a sealed root volume with AMFI and Library Validation enabled (`CoreTrustAnchor`), `libAngleMetalCompat.dylib` must be signed under `PatchCraft Software Signing` via `PatcherSupportPkg`; ad-hoc builds can still be tested directly with `DYLD_INSERT_LIBRARIES` against unhardened test binaries or on hosts with Library Validation disabled.

## Building and Testing

Portable policy tests (`make test`) and static analysis (`make analyze`) run on both Linux and macOS. Full kext, compatibility dylib, and Mach-O linker builds require macOS with Xcode Command Line Tools.

Fetch pinned `MacKernelSDK` and `Lilu.kext` dependencies (or pass `MACKERNELSDK=... LILU_KEXT=...`):

```sh
make deps
make all
make test
make analyze
make verify
```

## Linking a Target Metal Driver

Inspect available Mach-O header slack, attach `LC_LOAD_WEAK_DYLIB`, or unlink cleanly:

```sh
./build/Release/angle-metal-link status /path/to/AppleIntelHD4000GraphicsMTLDriver
./build/Release/angle-metal-link add /path/to/AppleIntelHD4000GraphicsMTLDriver
./build/Release/angle-metal-link remove /path/to/AppleIntelHD4000GraphicsMTLDriver
```

## Acknowledgments

- Sergio Vagni (`@Giovagni`, [chrome-oclp-gpu-fix](https://github.com/Giovagni/chrome-oclp-gpu-fix), MIT): Haswell `unpack_snorm4x8_to_float` vertex-shader miscompilation diagnosis, Monterey `3802` `[[max_total_threads_per_threadgroup(N)]]` compute-shader failure analysis, missing macOS 13-15 `MTLCompileOptions` selector findings, and Haswell (`MacBookPro11,1`, Iris 5100, macOS `15.8.3`) hardware verification of `libAngleMetalCompat.dylib` `0.1.4-rc.1` in issue #7.
- `@OKonnel`: NVIDIA Kepler (`iMac14,2`, GTX 780M, macOS `26.7.5`) hardware testing and Safari/Chrome WebGL benchmarking of `AngleMetalFixup` and `libAngleMetalCompat.dylib` (`0.1.1`-`0.1.3`).

## License

Licensed under the BSD 3-Clause License. See [LICENSE](../../LICENSE), [NOTICE](../../NOTICE), and [TRADEMARKS.md](../../TRADEMARKS.md).
