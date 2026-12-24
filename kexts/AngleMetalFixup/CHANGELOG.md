# Changelog

## 0.1.0

- Initial standalone `AngleMetalFixup.kext` Lilu plugin for browser-scoped `IOPlatformExpertDevice:model` gating on macOS 12 through macOS 26.
- Initial compiled `libAngleMetalCompat.dylib` userspace compatibility library replacing raw `cs_validate_page` code caves with per-device `-[_MTLDevice supportsFamily:]` classification, `dladdr` caller scoping, ANGLE feature override defaults, and conditional `MTLCompileOptionsInternal` math property fallbacks.
- Initial `angle-metal-link` Mach-O utility for idempotent `LC_LOAD_WEAK_DYLIB` attachment, removal, inspection, and ad-hoc re-signing on `MTLGPUFamilyMac1` Metal driver binaries.
