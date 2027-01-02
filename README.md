# LegacyMacKexts

Focused, open-source kernel extensions for legacy Intel Macs running newer macOS releases.

Each kext in `kexts/` is built and versioned independently so patchers such as BridgePatcher or OpenCore Legacy Patcher only inject what a specific Mac's hardware requires.

## Available Kexts

| Kext | Bundle ID | Target | Summary |
| --- | --- | --- | --- |
| [KeplerFixup](kexts/KeplerFixup/README.md) | `org.legacymackexts.KeplerFixup` | macOS 12-26 (`x86_64`) | Suppresses `IOAccelDisplayPipe::display_change_handler` fault-log flood and redundant GPU busy-lock cycles on NVIDIA Kepler AGPM speed-change events |
| [AppleHDAResourceProvider](kexts/AppleHDAResourceProvider/README.md) | `org.legacymackexts.AppleHDAResourceProvider` | macOS 26 (`x86_64`) | Standalone library kext supplying `HDAReadLocalResources` / `HDACancelResourceOp` for OpenCore-injected `AppleHDA.kext` by reading `.xml.zlib` resources from `/System/Library/Extensions/AppleHDA.kext/Contents/Resources` |
| [AngleMetalFixup](kexts/AngleMetalFixup/README.md) | `org.anglemetalfixup.AngleMetalFixup` | macOS 12-26 (`x86_64`) | Lilu kext, userspace `libAngleMetalCompat.dylib`, and `angle-metal-link` Mach-O utility enabling ANGLE Metal in browsers on legacy `MTLGPUFamilyMac1` Intel and NVIDIA Kepler Macs |
| [CoreTrustAnchor](kexts/CoreTrustAnchor/README.md) | `org.legacymackexts.CoreTrustAnchor` | macOS 11-26 (`x86_64`) | Lilu kext and codeless injector generator anchoring explicitly configured Root CA public keys in `CoreTrust.kext` so custom-signed root patches run with AMFI and Library Validation enabled |
| [AirPlayFixup](kexts/AirPlayFixup/README.md) | `org.legacymackexts.AirPlayFixup` | macOS 12-26 (`x86_64`) | Lilu kext that unlocks AirPlay to Mac on Apple-blocklisted Intel Macs (including T1 MacBook Pros) via a process-scoped `hw.model` sysctl hook without patching the `dyld` shared cache |
| [SetupAssistantFixup](kexts/SetupAssistantFixup/README.md) | `org.legacymackexts.SetupAssistantFixup` | macOS 26 (`x86_64`) | Lilu kext that skips macOS Tahoe `Setup Assistant` Metal Hello/Welcome bookend animations when no Metal `IOAccelerator` is active, preventing OOBE and post-OTA deadlocks |
| [BluetoothDaemonFixup](kexts/BluetoothDaemonFixup/README.md) | `org.legacymackexts.BluetoothDaemonFixup` | macOS 12-26 (`x86_64`, USB BT) | Lilu kext hardware-scoped to USB Bluetooth Macs/dongles that throttles `bluetoothd` `LeBroadcaster` advertising-failure retries via `DispatchQueue::after` and exits cleanly on unsolicited `bm3_usb` active-device removal |

## Repository Layout

- `kexts/<Name>/` - Self-contained kext source, `Info.plist`, `VERSION`, `Makefile`, `README.md`, and host unit tests
- `mk/kext.mk` - Shared kernel compilation, packaging, checksum, and static-analysis rules
- `scripts/verify_kext.py` - Static Mach-O, `Info.plist`, zip, and security verifier aligned with BridgePatcher's kext checks
- `third_party/` - Pinned `MacKernelSDK` and `Lilu.kext` fetched by `make deps` (gitignored)

## Building

Host unit tests and static analysis run on both Linux and macOS. Full kext compilation requires macOS with Xcode Command Line Tools.

```bash
# Run host unit tests (ASan + UBSan)
make test

# Fetch pinned MacKernelSDK and Lilu, then build and verify all kexts (macOS)
make deps
make all
make analyze
make verify
```

To target a single kext, pass `KEXTS=<Name>`:

```bash
make KEXTS=KeplerFixup test
make KEXTS=KeplerFixup all verify
```

## Releases

Each kext is versioned, tested, and released independently using per-kext tags:

- **RC / Test Builds (`<KextName>-vX.Y.Z-rc.N`):** Trigger `test-cycle.yml`, package `<KextName>-X.Y.Z-rc.N-{Release,Debug}.zip` (keeping `CFBundleVersion` at `X.Y.Z` inside `Info.plist`), attest provenance, publish a GitHub Pre-release with kext-scoped notes, and open/update a per-kext `Test Cycle: <Tag>` tracking issue.
- **Stable Releases (`<KextName>-vX.Y.Z`):** Trigger `release.yml`, verify the per-kext hardware test-cycle gate (at least one `verified-report` `PASS` and zero verified `FAIL`s, with an emergency `skip_gate` override on manual dispatch), build and attest `<KextName>-X.Y.Z-{Release,Debug}.zip`, and publish the stable release with kext-scoped notes.

Because GitHub Releases only assigns a single `Latest` badge per repository, downstream tools should resolve a specific kext by its `<KextName>-v*` tag prefix rather than `/releases/latest`.

## License

Licensed under the BSD 3-Clause License. See [LICENSE](LICENSE).
