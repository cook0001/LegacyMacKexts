# AppleHDAResourceProvider

Standalone open-source kernel library extension (`org.legacymackexts.AppleHDAResourceProvider`) for macOS 26 Tahoe on non-T2 Intel Macs.

## Purpose

When `AppleHDA.kext` is injected into `BootKernelExtensions.kc` via OpenCore, `OSKextRequestResource` cannot load `Platforms.xml.zlib` and `layout*.xml.zlib` through `kernelmanagerd` for a boot-injected kext. `AppleHDAResourceProvider` exports `HDAReadLocalResources` and `HDACancelResourceOp` with the same C ABI as `OSKextRequestResource` and `OSKextCancelRequest`, reading `.xml.zlib` resources directly from `/System/Library/Extensions/AppleHDA.kext/Contents/Resources` (provided by the `26.0 Beta 1-Stub` bundle) over kernel VFS once the root filesystem mounts.

- Does not embed or redistribute Apple XML resource files.
- Has no `Lilu` or `AppleALC` dependency, so official `AppleALC` remains untouched and `AppleHDA` still loads when `AppleALC` is disabled.
- Validates resource filenames strictly (`[A-Za-z0-9._-]`, no leading `.` or `..`, `.xml.zlib` suffix only), refuses symlinks and non-regular files, and caps allocations at 2 MiB.
- Delegates non-`com.apple.driver.AppleHDA` requests and non-local tags to `OSKextRequestResource` / `OSKextCancelRequest`.

## Building and Testing

```bash
make KEXTS=AppleHDAResourceProvider test
make KEXTS=AppleHDAResourceProvider analyze
make KEXTS=AppleHDAResourceProvider all verify
```
