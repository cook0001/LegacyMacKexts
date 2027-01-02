# BluetoothDaemonFixup

Lilu kernel extension (`org.legacymackexts.BluetoothDaemonFixup`) that prevents macOS 12–26 `/usr/sbin/bluetoothd` runaway CPU (`100%+`), multi-gigabyte memory growth, log flooding, and Bluetooth-Off deadlocks after a USB Broadcom Bluetooth controller disconnect or advertising failure.

## Background

On Intel Macs with internal USB Broadcom Bluetooth controllers (such as `BCM_20703A1` / `BCM_20702B0` on Haswell/Broadwell MacBook Pros, MacBook Airs, iMacs, and MacPro6,1) running macOS Monterey through Tahoe (`Darwin 21–25`), two defects in `/usr/sbin/bluetoothd` combine into an unrecoverable feedback loop:

1. **Orphaned USB transport on unsolicited disconnect (`bm3_usb` `BTDeviceDestroy`):** When IOKit delivers `kIOMessageServiceIsTerminated` (`0xe0000010`) during a transient USB bus drop or reset, `DeviceNotificationCB` calls `BTDeviceRemoved` -> `BTDeviceDestroy`, closes the USB interfaces, clears `global_usb_transport = NULL`, and returns without restarting `bluetoothd` or notifying the upper HCI stack. Subsequent HCI commands (such as Find My `ObjectDiscovery` advertising, `BCM_SetMultipleAdvInstanceEnable` opcode `0x0000FD4D`) immediately fail synchronously in `Send_Req` with `OI_HCITRANS_IO_ERROR` (`1205`), triggering a re-entrant `BT_VSC_SEND_INPROGRESS_ERROR` (`STATUS 3600`) cascade.
2. **Unbounded zero-delay advertising retry (`LeBroadcaster`):** When LE advertising fails asynchronously, `LeBroadcaster`'s completion handler resets advertising state and re-enqueues `updateAdvertisement` onto its dispatch queue via zero-delay `DispatchQueue::async` with no retry cap (unlike Apple's own 200 ms `DispatchQueue::after` handler for synchronous `OI_STATUS_BUSY`). Because `Send_Req` fails synchronously in memory, the loop spins at tens of thousands of iterations per second, flooding `com.apple.bluetooth.root` (deadlocking the Bluetooth Off toggle) and the PacketLogger serial queue (piling up unfreed heap buffers to `10+ GB` RAM alongside hundreds of megabytes of logs).

`BluetoothDaemonFixup` is hardware-scoped to systems that actually use `bluetoothd`'s USB HCI transport (`bm3_usb`):
- Built-in USB Bluetooth Intel Macs (`MacBook1,1`–`7,1`, `MacBookAir1,1`–`7,2`, `MacBookPro1,1`–`12,1`, `Macmini1,1`–`7,1`, `iMac4,1`–`19,2`, `MacPro1,1`–`6,1`), or
- Any Mac (including SMBIOS-spoofed hosts or UART/T2 Macs) with an active `IOUSBHostDevice` matching a USB Bluetooth HCI controller (`bDeviceClass == 0xE0` or Apple/Broadcom `0xFF`, `bDeviceSubClass == 0x01`, `bDeviceProtocol == 0x01`).

On UART-only Macs (`MacBook8,1`–`10,1`, `MacBookPro13,1`–`14,3`), Apple T2 Macs (`bridge-model` present), and VMs without a USB Bluetooth controller, the kext stays dormant with zero file reads and zero binary patching unless `-btdfxforce` is passed.

When active, `BluetoothDaemonFixup` resolves both target sites dynamically from `/usr/sbin/bluetoothd`'s `x86_64` Mach-O binary on `KAUTH_FILEOP_EXEC` (with zero hardcoded offsets and full cross-verification of stubs, `StackLock` helpers, and global symbol references), then applies two in-memory patches during code-signature validation (`_cs_validate_page` / `_cs_validate_range`) without modifying the sealed system volume:

- **Advertising retry throttle (`LeBroadcaster`):** Rewrites the zero-delay `DispatchQueue::async(queue, block)` call in the advertising-failure handler to `DispatchQueue::after(queue, delayMs, block)` (default `2000` ms, configurable via `btdfx_delay_ms=<N>`). Transient errors still recover cleanly after 2 seconds while persistent failures consume negligible CPU/RAM and keep `com.apple.bluetooth.root` responsive.
- **USB active-device disconnect recovery (`bm3_usb` `BTDeviceDestroy`):** In the `global_usb_transport == btdev` branch (`[bm3_usb][BTDeviceDestroy] active device`), exits cleanly via `exit(0)` so `launchd` respawns `bluetoothd` on demand and re-opens the re-enumerated USB controller—matching Apple's existing USB Control Pipe error recovery path. Intentional shutdowns (`OI_HciIfc_Terminate_USB` -> `Cleanup`) clear `global_usb_transport` beforehand and never enter this branch.

## Installing and Testing (Prebuilt Release / RC)

1. Download `BluetoothDaemonFixup-<version>-Release.zip` (or `-Debug.zip` with `-btdfxdbg` / `-liludbgall`) and `SHA256SUMS.txt` from the GitHub release page, then verify the checksum:

```sh
shasum -a 256 -c SHA256SUMS.txt --ignore-missing
```

2. Unzip and add `BluetoothDaemonFixup.kext` to a test OpenCore EFI (spare FAT32 USB drive recommended):
   - Copy `BluetoothDaemonFixup.kext` into `EFI/OC/Kexts/`.
   - Add a `Kernel -> Add` entry after `Lilu.kext` in `EFI/OC/config.plist` (`BundlePath = BluetoothDaemonFixup.kext`, `ExecutablePath = Contents/MacOS/BluetoothDaemonFixup`, `PlistPath = Contents/Info.plist`, `MinKernel = 21.0.0`, `Enabled = true`) and run `ocvalidate`.
3. Boot macOS 12–26 and verify telemetry and normal Bluetooth operation:
   - Check `ioreg -rn BluetoothDaemonFixup -d 1` (`status = active`, `plan-ready = Yes`, `resolve-ok = 1`, `resolve-error = ok`, `mismatch-count = 0`).
   - Verify Bluetooth toggles Off/On cleanly, pairs/connects peripherals normally, survives sleep/wake, and `bluetoothd` remains low CPU/RAM (`ps -o pid,rss,pcpu,command -p $(pgrep -x bluetoothd)`).

## Boot Arguments

- `-btdfxoff` (or `-liluoff`): Disable `BluetoothDaemonFixup`.
- `-btdfxdbg` (or `-liludbgall`): Enable verbose diagnostic syslog output.
- `-btdfxbeta` (or `-lilubetaall`): Enable on macOS versions newer than macOS 26 (Tahoe).
- `-btdfx-no-adv-retry`: Disable the `LeBroadcaster` retry-delay patch (USB exit patch only).
- `-btdfx-no-usb-exit`: Disable the `BTDeviceDestroy` active-device `exit(0)` patch (retry-delay patch only).
- `-btdfxforce`: Activate even on UART/T2/VM hosts with no detected USB Bluetooth controller (for testing).
- `btdfx_delay_ms=<N>`: Override the `LeBroadcaster` failure retry delay in milliseconds (clamped to `200`–`60000`, default `2000`).

## Diagnostics

After booting, inspect the published IORegistry status on `IOResources`:

```bash
ioreg -rn IOResources -d 1 | grep -i BluetoothDaemonFixup
ioreg -rn BluetoothDaemonFixup -d 1
```

`org.legacymackexts.BluetoothDaemonFixup` reports `status`, `stage`, `host-model`, `bridge-detected`, `known-usb-bt-mac`, `usb-bt-devices`, `usb-bt-ever-detected`, `page-route`, `range-route`, `exec-listener`, `usb-notifier`, `plan-ready`, `exec-hits`, `resolve-ok`, `resolve-fail`, `adv-retry-patched`, `usb-exit-patched`, `mismatch-count`, `skipped-hardware`, `adv-retry-file-offset`, `usb-exit-file-offset`, `retry-delay-ms`, and `resolve-error`.

## Building and Testing

From the repository root:

```bash
make KEXTS=BluetoothDaemonFixup test
make KEXTS=BluetoothDaemonFixup all analyze verify
```

## License

Licensed under the BSD 3-Clause License. See [../../LICENSE](../../LICENSE).
