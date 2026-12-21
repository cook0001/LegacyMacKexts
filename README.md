# LegacyMacKexts

Focused, open-source Lilu kernel extensions for legacy Intel Macs running newer macOS releases.

Each kext in `kexts/` is built and versioned independently so patchers such as BridgePatcher or OpenCore Legacy Patcher only inject what a specific Mac's hardware requires.

## Available Kexts

| Kext | Bundle ID | Target | Summary |
| --- | --- | --- | --- |
| [KeplerFixup](kexts/KeplerFixup/README.md) | `org.legacymackexts.KeplerFixup` | macOS 12-26 (`x86_64`) | Suppresses `IOAccelDisplayPipe::display_change_handler` fault-log flood and redundant GPU busy-lock cycles on NVIDIA Kepler AGPM speed-change events |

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

Each kext is tagged independently using `<KextName>-vX.Y.Z` (for example, `KeplerFixup-v0.1.0`). Pushing a matching tag runs the macOS release workflow, verifies the Release and Debug bundles, attests build provenance, and publishes both archives alongside `SHA256SUMS.txt`.

## License

Licensed under the BSD 3-Clause License. See [LICENSE](LICENSE).
