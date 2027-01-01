# AirPlayFixup

Lilu kernel extension (`org.legacymackexts.AirPlayFixup`) that unlocks AirPlay to Mac (AirPlay Receiver) on Apple-blocklisted Intel Macs — including Apple T1 MacBook Pros (`MacBookPro13,2`, `MacBookPro13,3`, `MacBookPro14,2`, `MacBookPro14,3`) — without modifying the `dyld` shared cache.

## Background

On macOS 12–26, `AirPlaySupport.framework` (`APSSystemSupportsWiFiUDM`) determines AirPlay Receiver eligibility by calling `CoreUtils`'s `GetDeviceModelString()`, which queries `sysctlbyname("hw.model")` and compares the model string against a hardcoded blocklist.

Patching that blocklist in memory via `_cs_validate_page` (as `FeatureUnlock.kext` does) modifies a 4 KiB page inside the APFS-authenticated Cryptex `dyld_shared_cache`. Under memory pressure, when macOS evicts and re-pages an adjacent clean page in the same 16 KiB APFS verification group, `decmpfs_pagein_compressed` / `VNOP_VERIFY` fails with `EBADMSG (94)` and terminates `ControlCenter` with `SIGBUS` (disappearing menu bar items).

`AirPlayFixup` avoids `dyld_shared_cache` patching entirely. Instead, it hooks the `hw.model` sysctl handler and returns a form-factor-matched supported model string (`MacBookPro16,1`, `MacBookPro16,2`, `iMac20,1`, or `MacPro7,1`) strictly to AirPlay Receiver processes:

- `ControlCenter`
- `AirDropHandoffExtension`
- `AirDropHandoffIntentsExtension`
- `AirPlayXPCHelper`
- `AirPlayUIAgent`
- `System Preferences` (macOS 12 Monterey Sharing pane)

Every other process sees the real hardware `hw.model`, native SMBIOS, and native T1 `DataHub` / Touch ID state untouched. On already-supported models, or on Apple T2 Macs (`bridge-model` present in IODeviceTree) unless `-airplay-allow-t2` is set, the kext stays dormant without installing a sysctl hook.

## Installing and Testing (Prebuilt Release / RC)

1. Download `AirPlayFixup-<version>-Release.zip` (or `-Debug.zip` with `-airplaydbg` / `-liludbgall`) and `SHA256SUMS.txt` from the GitHub release page, then verify the checksum:

```sh
shasum -a 256 -c SHA256SUMS.txt --ignore-missing
```

2. Unzip and install `AirPlayFixup.kext` on a test OpenCore EFI (spare FAT32 USB drive recommended):
   - Copy `AirPlayFixup.kext` into `EFI/OC/Kexts/`.
   - Add a `Kernel -> Add` entry after `Lilu.kext` in `EFI/OC/config.plist` (`BundlePath = AirPlayFixup.kext`, `ExecutablePath = Contents/MacOS/AirPlayFixup`, `PlistPath = Contents/Info.plist`, `MinKernel = 21.0.0`, `Enabled = true`) and validate with `ocvalidate`.
   - Disable `FeatureUnlock.kext` (or boot with `-disable_airplay` / without FeatureUnlock's AirPlay patch) so you are testing `AirPlayFixup`'s `hw.model` sysctl hook without `dyld_shared_cache` patching.
3. Boot macOS and verify:
   - Check `ioreg -rn AirPlayFixup -d 1` confirms `status=active` and `hook-active=Yes` on blocklisted non-T2 Macs (and `dormant` on already-supported models or T2 Macs unless `-airplay-allow-t2` is passed).
   - Confirm `sysctl hw.model` in Terminal still returns your real hardware model (and Touch ID / T1 stays intact on T1 MacBook Pros).
   - Enable **AirPlay Receiver** in System Settings -> General -> AirDrop & Handoff, stream audio/video from an iPhone/iPad/Mac, and observe stability under memory pressure (no `ControlCenter` `SIGBUS` crashes).

## Boot Arguments

- `-airplayoff` (or `-liluoff`): Disable `AirPlayFixup`.
- `-airplaydbg` (or `-liludbgall`): Enable milestone syslog entries for spoofed `hw.model` queries.
- `-airplaybeta` (or `-lilubetaall`): Enable on macOS versions newer than macOS 26 (Tahoe).
- `-airplay-allow-t2`: Allow activation on T2 Macs (`Macmini8,1`) when no other kext owns the `hw.model` sysctl route.
- `airplay-model=<Model>`: Override the spoofed model string returned to AirPlay Receiver processes (e.g., `airplay-model=MacBookPro16,1`).

## Diagnostics

After booting, inspect the published IORegistry status on `IOResources`:

```bash
ioreg -rn IOResources -d 1 | grep -i AirPlayFixup
ioreg -rn AirPlayFixup -d 1
```

`org.legacymackexts.AirPlayFixup` reports `status`, `stage`, `dt-model`, `lilu-model`, `host-model`, `spoof-model`, `bridge-detected`, `sysctl-root-match`, `oid-source`, `hw-node-found`, `oid-found`, `oid-handler-found`, `route-mode`, `route-error`, and `hook-active`.

## Building and Testing

From the repository root:

```bash
make KEXTS=AirPlayFixup test
make KEXTS=AirPlayFixup all analyze verify
```

## License

Licensed under the BSD 3-Clause License. See [../../LICENSE](../../LICENSE).
