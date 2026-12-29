# Changelog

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
