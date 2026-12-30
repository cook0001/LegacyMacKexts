# Changelog

## 0.1.4

- Add pure-C11 Metal Shading Language (MSL) shader rewriter (`common/angle_shader.{h,c}`) hooked into `-[_MTLDevice newLibraryWithSource:options:error:]` and `-[_MTLDevice newLibraryWithSource:options:completionHandler:]` inside `libAngleMetalCompat.dylib` (keeping linkage strictly limited to `libobjc.A.dylib` and `libSystem.B.dylib`):
  - Replaces `metal::unpack_snorm4x8_to_float` / `unpack_unorm4x8_to_float` calls with UB-free bitwise helpers on non-native-Mac2 `ANGLE_DEVICE_INTEL_MAC1` devices (`AppleIntelHD4000` / `HD5000` / `BDW` sharing `libIGIL-Metal.dylib`), fixing blank WebGL draws on Haswell where the legacy Intel Metal compiler miscompiles constant-buffer `unpack_snorm4x8_to_float` in vertex shaders (#7).
  - Strips `[[max_total_threads_per_threadgroup(N)]]` occupancy attributes on non-native-Mac2 Intel Mac1 and NVIDIA Kepler devices running on Monterey-era `GPUCompiler` `3802`, fixing WebGPU compute pipeline compilation failures.
  - Leaves native `MTLGPUFamilyMac2` GPUs (Skylake+ Intel, AMD, Apple Silicon) and unchanged shaders on the zero-allocation fast path.
- Backfill remaining macOS 13–15 `MTLCompileOptionsInternal` selectors missing from `12.5` and `13.2.1` `MetalOld.dylib` with ABI-exact x86_64 Objective-C type encodings (`optimizationLevel`, `maxTotalThreadsPerThreadgroup`, `enableLogging`, `allowReferencingUndefinedSymbols`, `compileSymbolVisibility`, and 24-byte `MTLSize` `requiredThreadsPerThreadgroup`), added conditionally only when absent.
- Keep `libAngleMetalCompat.dylib` Mach-O `-compatibility_version` pinned to `0.1.0` alongside `-current_version 0.1.4` for drop-in ABI compatibility with pre-linked Metal drivers.
- Credit to Sergio Vagni (`@Giovagni`, `chrome-oclp-gpu-fix`, MIT) for isolating the Haswell `unpack_snorm4x8_to_float` vertex-shader miscompile, the `3802` `max_total_threads_per_threadgroup` compiler error, and the missing `MTLCompileOptions` 13-15 selectors, and for hardware verification of `libAngleMetalCompat.dylib` `0.1.4-rc.1` on Haswell (`MacBookPro11,1`, Iris 5100).
- Hardware testing credit to `@OKonnel` for NVIDIA Kepler (`iMac14,2`, GTX 780M, macOS `26.7.5`) verification and Safari/Chrome WebGL benchmarking across `0.1.1`-`0.1.3`.

## 0.1.3

- Enforce fail-closed runtime platform gating inside `AngleMetalFixup.kext` before registering the Lilu kernel patcher callback (and re-verified inside `onPatcherLoad`): refuses to install `_mac_iokit_check_get_property` on any Apple T2 hardware (detected via `IODeviceTree` `bridge-model`, all 16 T2 board-IDs, and all 16 T2 SMBIOS models) or any SMBIOS model outside ANGLE's pre-2016 blacklist.
- Add shared C11 policy predicates (`angle_is_t2_model`, `angle_is_t2_board_id`, `angle_is_smbios_blacklisted`, `angle_should_activate_kernel_hook`) and unit tests covering all 16 T2 models/board-IDs, spoofed SMBIOS combinations, and malformed inputs.

## 0.1.2

- Cache per-call-site caller image classification in `libAngleMetalCompat.dylib` using a lock-free direct-mapped `caller_pc` table invalidated on dyld image removal (`_dyld_register_func_for_remove_image`), eliminating per-draw-call `dladdr()` / `findClosestSymbol` overhead in Safari WebGL.
- Use `dyld_image_path_containing_address` (resolved dynamically with `dladdr()` fallback) on cache misses to avoid symbol-table resolution when classifying new call sites.
- Keep `libAngleMetalCompat.dylib` Mach-O `-compatibility_version` pinned to `0.1.0` alongside `-current_version 0.1.2` for drop-in ABI compatibility with pre-linked Metal drivers.

## 0.1.1

- Stop setting `ANGLE_FEATURE_OVERRIDES_ENABLED=hasEvents` in `libAngleMetalCompat.dylib` so ANGLE's native `!isNVIDIA()` guard (`crbug.com/1136673`) stays active on NVIDIA Kepler while Intel and AMD GPUs keep `hasEvents` enabled natively.
- Keep `libAngleMetalCompat.dylib` Mach-O `-compatibility_version` pinned to `0.1.0` alongside `-current_version 0.1.1` for drop-in ABI compatibility with pre-linked Metal drivers.

## 0.1.0

- Initial standalone `AngleMetalFixup.kext` Lilu plugin for browser-scoped `IOPlatformExpertDevice:model` gating on macOS 12 through macOS 26.
- Initial compiled `libAngleMetalCompat.dylib` userspace compatibility library replacing raw `cs_validate_page` code caves with per-device `-[_MTLDevice supportsFamily:]` classification, `dladdr` caller scoping, ANGLE feature override defaults, and conditional `MTLCompileOptionsInternal` math property fallbacks.
- Initial `angle-metal-link` Mach-O utility for idempotent `LC_LOAD_WEAK_DYLIB` attachment, removal, inspection, and ad-hoc re-signing on `MTLGPUFamilyMac1` Metal driver binaries.
