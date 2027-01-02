// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef BLUETOOTH_DAEMON_FIXUP_POLICY_HPP
#define BLUETOOTH_DAEMON_FIXUP_POLICY_HPP

#include <stddef.h>
#include <stdint.h>

namespace btdfx {

constexpr const char *kBluetoothdPath = "/usr/sbin/bluetoothd";
constexpr const char *kBluetoothdBasename = "bluetoothd";
constexpr const char *kActiveDeviceDestroyString = "[bm3_usb][BTDeviceDestroy] active device\n";

constexpr uint32_t kDefaultRetryDelayMs = 2000U;
constexpr uint32_t kMinRetryDelayMs = 200U;
constexpr uint32_t kMaxRetryDelayMs = 60000U;

constexpr size_t kAdvRetryPatchLen = 70;
constexpr size_t kUsbExitPatchLen = 11;
constexpr size_t kMaxPatchBytes = kAdvRetryPatchLen;
constexpr size_t kMinScratchSize = 4096;

struct ReadCallbacks {
	bool (*read)(void *ctx, uint64_t offset, void *dst, size_t size);
	void *ctx;
	uint64_t fileSize;
};

struct ResolveOptions {
	bool patchAdvRetry;
	bool patchUsbExit;
	uint32_t retryDelayMs;
};

struct PatchSite {
	bool valid;
	uint64_t fileOffset;
	uint64_t vmAddr;
	uint8_t expected[kMaxPatchBytes];
	uint8_t replacement[kMaxPatchBytes];
	uint8_t length;
};

struct ResolvedPlan {
	uint64_t sliceOffset;
	uint64_t sliceSize;
	PatchSite advRetry;
	PatchSite usbExit;
	uint64_t dispatchAsyncVa;
	uint64_t dispatchAfterVa;
	uint64_t exitStubVa;
	uint32_t retryDelayMs;
	const char *error;
};

struct ApplyResult {
	size_t appliedCount;
	bool appliedAdvRetry;
	bool appliedUsbExit;
	bool expectedMismatch;
};

bool isBluetoothdPath(const char *path) noexcept;
bool isBluetoothdBasename(const char *name) noexcept;
uint32_t clampRetryDelayMs(uint32_t rawMs) noexcept;

const char *selectHostModel(const char *dtModel, const char *liluModel) noexcept;
bool isKnownUsbBluetoothMacModel(const char *model) noexcept;
bool isBluetoothUsbDevice(uint16_t vendorId,
                          uint16_t productId,
                          uint8_t deviceClass,
                          uint8_t deviceSubClass,
                          uint8_t deviceProtocol) noexcept;
bool shouldPatchForHardware(bool knownUsbBtMac,
                            int32_t usbBtDeviceCount,
                            bool usbBtEverDetected,
                            bool forcePatch) noexcept;

bool rangeOverlapsPlan(uint64_t rangeFileOffset,
                       size_t rangeSize,
                       const ResolvedPlan &plan,
                       bool patchAdvRetry,
                       bool patchUsbExit) noexcept;

bool resolveBluetoothdPlan(const ReadCallbacks &reader,
                           uint8_t *scratch,
                           size_t scratchSize,
                           ResolvedPlan &outPlan,
                           const ResolveOptions &opts) noexcept;

ApplyResult applyPatchesToRange(uint64_t rangeFileOffset,
                                uint8_t *buffer,
                                size_t bufferSize,
                                const ResolvedPlan &plan,
                                bool patchAdvRetry,
                                bool patchUsbExit) noexcept;

} // namespace btdfx

#endif // BLUETOOTH_DAEMON_FIXUP_POLICY_HPP
