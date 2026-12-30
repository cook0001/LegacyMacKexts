# KeplerFixup

Lilu kernel extension (`org.legacymackexts.KeplerFixup`) for NVIDIA Kepler GPUs running root-patched macOS 12 Monterey through macOS 26 Tahoe.

## What It Fixes

### `IOAccelDisplayPipe::display_change_handler` Fault-Log Flood

On Kepler GPUs using `NVDAResman.kext` (`12.0 Beta 6`), every AGPM P-state transition calls `IONDRVFramebuffer::ndrvUpdatePowerState()`, which emits `kIOFBNotifyWillChangeSpeed` (`9`) and `kIOFBNotifyDidChangeSpeed` (`10`) across all 4 `NVDA` framebuffer heads.

Modern stock `IOAcceleratorFamily2.kext` unconditionally logs `OS_LOG_TYPE_FAULT` (`0x11`) on both entry and exit of `IOAccelDisplayPipe::display_change_handler` and takes the accelerator busy lock twice per event—even though `nvAccelerator::systemWillChangeSpeed()` and `nvAccelerator::systemDidChangeSpeed()` in `GeForce.kext` are empty no-ops. Each P-state step produces 16 disk-persisted fault entries (32 per ramp-up/idle cycle) and 16 redundant GPU busy-lock cycles.

`KeplerFixup` routes `IOAccelDisplayPipe::display_change_handler` in `com.apple.iokit.IOAcceleratorFamily2` and returns `kIOReturnSuccess` immediately when:

- `event` is `kIOFBNotifyWillChangeSpeed` (`9`) or `kIOFBNotifyDidChangeSpeed` (`10`), and
- the framebuffer `IOFramebuffer *` passes `metaCast("NVDA")`.

`IONDRVFramebuffer::ndrvUpdatePowerState()` continues to execute `cscSetPowerState` for AGPM power management normally, all non-speed display/sleep/wake notifications pass through untouched, and non-`NVDA` GPUs (such as an integrated Intel GPU) are completely unaffected.

## Supported Range

- **macOS:** 12 Monterey (Darwin 21) through 26 Tahoe (Darwin 25)
- **Architecture:** `x86_64` (compatible with pre-Haswell and Haswell+ Intel Macs)
- **Boot Mode:** Normal boot (`LiluAPI::AllowNormal`)
- **Dependencies:** `Lilu.kext` >= `1.2.0`

## Boot Arguments

| Argument | Effect |
| --- | --- |
| `-kepleroff` | Disables `KeplerFixup` completely |
| `-keplerdbg` | Enables throttled suppression milestone logging (`1, 10, 100, ...`) and Lilu debug output |
| `-keplerbeta` | Allows loading on macOS versions newer than Tahoe (Darwin 25) |
| `-kepler-nospeedfix` | Disables the `display_change_handler` speed-change suppression hook |

## Verifying on macOS

After booting with `KeplerFixup.kext` injected after `Lilu.kext`:

```bash
# Confirm hook attachment (and milestones if booted with -keplerdbg)
log show --last 5m --predicate 'eventMessage CONTAINS "KeplerFixup"'

# Confirm display_change_handler events 9/10 no longer flood the log
log show --last 5m --predicate 'eventMessage CONTAINS "display_change_handler"'
```

## Acknowledgments

- `@OKonnel`: NVIDIA Kepler (`iMac14,2`, GTX 780M, macOS `26.7.5`) hardware testing and verification.
