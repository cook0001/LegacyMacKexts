# SetupAssistantFixup

Lilu kernel extension (`org.legacymackexts.SetupAssistantFixup`) that prevents macOS 26 (Tahoe) `Setup Assistant` from deadlocking on its Metal-backed Hello and Welcome bookend animations when no Metal GPU accelerator is active.

## Background

On macOS Tahoe (`Darwin 25`), `/System/Library/CoreServices/Setup Assistant.app/Contents/MacOS/Setup Assistant` uses `SASBookendViewProvider` (`SetupAssistantSupportUI.framework`, backed by `HelloMetalLayer`) for both:

- The clean-install OOBE Hello screen (`-[MacBuddyWindowController shouldShowHello]` / `setupHelloWindow`)
- The post-OTA and post-OOBE exit Welcome transition (`-[MacBuddyWindowController shouldSkipWelcomeToMac]` / `prepareToExit` / `readyToExit`)

When `MTLCreateSystemDefaultDevice()` returns `nil` (pre-patch OTA upgrades, clean installs before root patches, Non-Metal GPUs, or non-Metal VMs), `BackgroundTextureCreator` fails with `Fail to create texture!`, `startAnimation` stalls in `Waiting for background data`, and `Setup Assistant` remains fullscreen while ignoring `SIGTERM`—blocking completion of OOBE and burying the desktop and patcher prompts.

`SetupAssistantFixup` resolves the exact file offsets of `-[MacBuddyWindowController shouldSkipWelcomeToMac]` and `-[MacBuddyWindowController shouldShowHello]` dynamically from `Setup Assistant`'s `x86_64` Mach-O Objective-C metadata when `Setup Assistant` executes (`KAUTH_FILEOP_EXEC`), without hardcoded offsets or brittle instruction signatures. While zero Metal `IOAccelerator` instances (carrying a non-empty `MetalPluginName` property) are registered in IORegistry, it patches those two entry points in memory after code-signature validation (`_cs_validate_page` / `_cs_validate_range`):

- `shouldSkipWelcomeToMac` returns `YES` (`movl $1, %eax; retq`)
- `shouldShowHello` returns `NO` (`xorl %eax, %eax; retq`)

Once any Metal `IOAccelerator` driver is loaded (native Metal GPUs or patched legacy Metal Macs), the kext stays dormant with zero file reads and zero binary patching.

## Boot Arguments

- `-safoff` (or `-liluoff`): Disable `SetupAssistantFixup`.
- `-safdbg` (or `-liludbgall`): Enable verbose diagnostic syslog output.
- `-safbeta` (or `-lilubetaall`): Enable on macOS versions newer than macOS 26 (Tahoe).
- `-safforce`: Patch `Setup Assistant` even when a Metal `IOAccelerator` is present (for testing).
- `-saf-keep-hello`: Only patch `shouldSkipWelcomeToMac`, leaving `shouldShowHello` untouched.

## Diagnostics

After booting, inspect the published IORegistry status on `IOResources`:

```bash
ioreg -rn IOResources -d 1 | grep -i SetupAssistantFixup
ioreg -rn SetupAssistantFixup -d 1
```

`org.legacymackexts.SetupAssistantFixup` reports `status`, `stage`, `page-route`, `range-route`, `exec-listener`, `accel-notifier`, `metal-accelerators`, `plan-ready`, `exec-hits`, `resolve-ok`, `resolve-fail`, `welcome-patched`, `hello-patched`, `mismatch-count`, `skipped-metal`, `welcome-file-offset`, `hello-file-offset`, and `resolve-error`.

## Building and Testing

From the repository root:

```bash
make KEXTS=SetupAssistantFixup test
make KEXTS=SetupAssistantFixup all analyze verify
```

## License

Licensed under the BSD 3-Clause License. See [../../LICENSE](../../LICENSE).
