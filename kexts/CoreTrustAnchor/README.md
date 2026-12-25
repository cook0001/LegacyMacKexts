# CoreTrustAnchor

Lilu kernel extension (`org.legacymackexts.CoreTrustAnchor`) that registers explicitly configured Root CA trust anchors in macOS `CoreTrust.kext` so custom-signed root-patch drivers and frameworks run with AMFI and Library Validation enabled on x86_64 macOS Big Sur through Tahoe (Darwin 20–25).

## Architecture

- `CoreTrustAnchor.kext`: Hooks `_X509ChainGetAppleRootUsingKeyIdentifier` and `_X509PolicySetFlagsForRoots` in `com.apple.kext.CoreTrust` using Lilu long routing, resolves `_AppleRootFlags` dynamically from the loaded `CoreTrust` image, and exposes a lock-free table of up to 16 immutable trust anchors. Native Apple roots always take precedence, and policy flags are only applied when the CoreTrust verification policy permits Apple roots (`policy[0x10] & 0x1`).
- Codeless anchor injector kexts (such as `PatchCraftAnchor.kext`): Contain only `Contents/Info.plist` with public `CoreTrustRootSPKI` (DER `SubjectPublicKeyInfo`) and `CoreTrustRootSKID` (20–32 byte raw `SubjectKeyIdentifier`). No private key material is stored in any kext.

## OpenCore Load Order

1. `Lilu.kext`
2. `CoreTrustAnchor.kext` (`MinKernel: 20.0.0`, `MaxKernel: 25.99.99`)
3. Codeless anchor kext(s), e.g. `PatchCraftAnchor.kext` (`ExecutablePath: ""`)

## Boot Arguments

- `-ctanchoroff`: Disable `CoreTrustAnchor.kext`.
- `-ctanchordbg`: Log anchor match milestones (also enabled by `-liludbgall`).
- `-ctanchorbeta`: Allow loading on macOS releases newer than Darwin 25 (Tahoe).

## Generating a Codeless Anchor Kext

```sh
python3 kexts/CoreTrustAnchor/tools/make_anchor_kext.py \
  --anchor dev.patchcraft.root-ca=/path/to/root.cert.pem \
  --output PatchCraftAnchor.kext \
  --bundle-id dev.patchcraft.PatchCraftAnchor
```

## Building and Verifying

```sh
make KEXTS=CoreTrustAnchor test analyze
make KEXTS=CoreTrustAnchor all verify
python3 -W error -m unittest discover -s tests -v
```

## License

BSD 3-Clause License. See [LICENSE](../../LICENSE).
