// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "resource_policy.hpp"

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/vnode.h>

namespace {

enum class RequestState : uint8_t {
	Pending = 0,
	Running = 1,
	Cancelled = 2,
	Delivering = 3,
};

struct ResourceRequest {
	ResourceRequest *next;
	thread_call_t call;
	OSKextRequestResourceCallback callback;
	void *context;
	OSKextRequestTag tag;
	RequestState state;
	char path[hda_resource::kMaxPathLen];
};

// Bounded wait for rootfs mount when BootKC starts AppleHDA before vfs_mountroot completes.
constexpr uint32_t kRootWaitIntervalMs = 100U;
constexpr uint32_t kRootWaitMaxAttempts = 600U;
constexpr size_t kReadChunkBytes = 64U * 1024U;

IOLock *gLock = nullptr;
ResourceRequest *gActiveHead = nullptr;
uint32_t gNextTag = hda_resource::kTagBase;
uint32_t gInFlightCount = 0;
bool gStopping = false;

bool isTagActiveLocked(uint32_t tag) {
	for (ResourceRequest *cur = gActiveHead; cur != nullptr; cur = cur->next) {
		if (cur->tag == tag) {
			return true;
		}
	}
	return false;
}

void unlinkRequestLocked(ResourceRequest *target) {
	ResourceRequest **link = &gActiveHead;
	while (*link != nullptr) {
		if (*link == target) {
			*link = target->next;
			target->next = nullptr;
			return;
		}
		link = &(*link)->next;
	}
}

bool waitForRootFilesystem(ResourceRequest *req, vfs_context_t ctx) {
	for (uint32_t attempt = 0; attempt < kRootWaitMaxAttempts; ++attempt) {
		IOLockLock(gLock);
		const bool cancelled = (req->state == RequestState::Cancelled);
		IOLockUnlock(gLock);
		if (cancelled) {
			return false;
		}

		vnode_t dirVp = nullptr;
		const errno_t err = vnode_lookup(hda_resource::kRootMountProbeDir, 0, &dirVp, ctx);
		if (err == 0 && dirVp != nullptr) {
			vnode_put(dirVp);
			return true;
		}

		IOSleep(kRootWaitIntervalMs);
	}
	return false;
}

OSReturn readResourceFromDisk(const char *path, vfs_context_t ctx, void **outBuf, size_t *outLen) {
	*outBuf = nullptr;
	*outLen = 0;

	vnode_t vp = nullptr;
	const errno_t openErr = vnode_open(path, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
	if (openErr != 0 || vp == nullptr) {
		return (openErr == ENOENT || openErr == ENOTDIR)
			? kOSKextReturnNotFound
			: kOSKextReturnInternalError;
	}

	if (!vnode_isreg(vp)) {
		vnode_close(vp, FREAD, ctx);
		return kOSKextReturnNotFound;
	}

	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	const errno_t attrErr = vnode_getattr(vp, &va, ctx);
	if (attrErr != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size)) {
		vnode_close(vp, FREAD, ctx);
		return kOSKextReturnInternalError;
	}

	if (va.va_data_size == 0 || va.va_data_size > hda_resource::kMaxResourceBytes) {
		vnode_close(vp, FREAD, ctx);
		return kOSKextReturnBadData;
	}

	const size_t fileSize = static_cast<size_t>(va.va_data_size);
	void *buf = IOMalloc(fileSize);
	if (buf == nullptr) {
		vnode_close(vp, FREAD, ctx);
		return kOSKextReturnNoMemory;
	}

	size_t offset = 0;
	while (offset < fileSize) {
		const size_t remaining = fileSize - offset;
		const int chunk = static_cast<int>(remaining < kReadChunkBytes ? remaining : kReadChunkBytes);
		int resid = 0;
		const int readErr = vn_rdwr(
			UIO_READ,
			vp,
			static_cast<caddr_t>(buf) + offset,
			chunk,
			static_cast<off_t>(offset),
			UIO_SYSSPACE,
			0,
			vfs_context_ucred(ctx),
			&resid,
			vfs_context_proc(ctx));
		if (readErr != 0 || resid < 0 || resid >= chunk) {
			IOFree(buf, fileSize);
			vnode_close(vp, FREAD, ctx);
			return kOSKextReturnInternalError;
		}
		offset += static_cast<size_t>(chunk - resid);
	}

	vnode_close(vp, FREAD, ctx);
	*outBuf = buf;
	*outLen = fileSize;
	return kOSReturnSuccess;
}

void finishRequest(ResourceRequest *req, void *buf, size_t bufLen) {
	if (buf != nullptr && bufLen > 0) {
		IOFree(buf, bufLen);
	}
	if (req->call != nullptr) {
		thread_call_free(req->call);
	}
	IOFree(req, sizeof(ResourceRequest));

	IOLockLock(gLock);
	if (gInFlightCount > 0) {
		--gInFlightCount;
	}
	IOLockUnlock(gLock);
}

void workerThunk(thread_call_param_t param0, thread_call_param_t) {
	auto *req = static_cast<ResourceRequest *>(param0);

	IOLockLock(gLock);
	if (req->state == RequestState::Cancelled) {
		unlinkRequestLocked(req);
		IOLockUnlock(gLock);
		finishRequest(req, nullptr, 0);
		return;
	}
	req->state = RequestState::Running;
	IOLockUnlock(gLock);

	void *buf = nullptr;
	size_t bufLen = 0;
	OSReturn result = kOSKextReturnNotFound;

	vfs_context_t ctx = vfs_context_create(nullptr);
	if (ctx == nullptr) {
		result = kOSKextReturnNoMemory;
	} else {
		if (waitForRootFilesystem(req, ctx)) {
			result = readResourceFromDisk(req->path, ctx, &buf, &bufLen);
		} else {
			result = kOSKextReturnTimeout;
		}
		vfs_context_rele(ctx);
	}

	IOLockLock(gLock);
	unlinkRequestLocked(req);
	if (req->state == RequestState::Cancelled) {
		IOLockUnlock(gLock);
		finishRequest(req, buf, bufLen);
		return;
	}
	req->state = RequestState::Delivering;
	const OSKextRequestTag tag = req->tag;
	const OSKextRequestResourceCallback cb = req->callback;
	void *context = req->context;
	IOLockUnlock(gLock);

	// OSKextRequestResource contract: buffer is owned by provider and valid for callback duration.
	cb(tag, result, buf, static_cast<uint32_t>(bufLen), context);
	finishRequest(req, buf, bufLen);
}

} // namespace

extern "C" {

__attribute__((visibility("default")))
OSReturn HDAReadLocalResources(
	const char *kextIdentifier,
	const char *resourceName,
	OSKextRequestResourceCallback callback,
	void *context,
	OSKextRequestTag *requestTagOut) {
	if (requestTagOut != nullptr) {
		*requestTagOut = kOSKextRequestTagInvalid;
	}
	if (kextIdentifier == nullptr || resourceName == nullptr || callback == nullptr) {
		return kOSKextReturnInvalidArgument;
	}
	if (gLock == nullptr || !hda_resource::isAppleHDABundleId(kextIdentifier)) {
		return OSKextRequestResource(kextIdentifier, resourceName, callback, context, requestTagOut);
	}

	char pathBuf[hda_resource::kMaxPathLen];
	if (!hda_resource::buildResourcePath(resourceName, pathBuf, sizeof(pathBuf))) {
		return kOSKextReturnInvalidArgument;
	}

	auto *req = static_cast<ResourceRequest *>(IOMalloc(sizeof(ResourceRequest)));
	if (req == nullptr) {
		return kOSKextReturnNoMemory;
	}
	req->next = nullptr;
	req->call = nullptr;
	req->callback = callback;
	req->context = context;
	req->tag = kOSKextRequestTagInvalid;
	req->state = RequestState::Pending;
	for (size_t i = 0; i < sizeof(req->path); ++i) {
		req->path[i] = pathBuf[i];
		if (pathBuf[i] == '\0') {
			break;
		}
	}

	req->call = thread_call_allocate(workerThunk, req);
	if (req->call == nullptr) {
		IOFree(req, sizeof(ResourceRequest));
		return kOSKextReturnNoMemory;
	}

	IOLockLock(gLock);
	if (gStopping) {
		IOLockUnlock(gLock);
		thread_call_free(req->call);
		IOFree(req, sizeof(ResourceRequest));
		return kOSKextReturnStopping;
	}

	const uint32_t startTag = gNextTag;
	uint32_t candidate = startTag;
	while (isTagActiveLocked(candidate)) {
		candidate = hda_resource::nextTag(candidate);
		if (candidate == startTag) {
			IOLockUnlock(gLock);
			thread_call_free(req->call);
			IOFree(req, sizeof(ResourceRequest));
			return kOSKextReturnNoResources;
		}
	}

	gNextTag = hda_resource::nextTag(candidate);
	req->tag = candidate;
	req->next = gActiveHead;
	gActiveHead = req;
	++gInFlightCount;

	if (requestTagOut != nullptr) {
		*requestTagOut = candidate;
	}
	thread_call_enter(req->call);
	IOLockUnlock(gLock);
	return kOSReturnSuccess;
}

__attribute__((visibility("default")))
OSReturn HDACancelResourceOp(OSKextRequestTag requestTag, void **contextOut) {
	if (gLock == nullptr || !hda_resource::isLocalResourceTag(requestTag)) {
		return OSKextCancelRequest(requestTag, contextOut);
	}

	IOLockLock(gLock);
	ResourceRequest *found = nullptr;
	for (ResourceRequest *cur = gActiveHead; cur != nullptr; cur = cur->next) {
		if (cur->tag == requestTag) {
			found = cur;
			break;
		}
	}

	if (found == nullptr ||
		found->state == RequestState::Cancelled ||
		found->state == RequestState::Delivering) {
		IOLockUnlock(gLock);
		return kOSKextReturnNotFound;
	}

	void *savedContext = found->context;
	if (found->state == RequestState::Pending && thread_call_cancel(found->call)) {
		unlinkRequestLocked(found);
		if (gInFlightCount > 0) {
			--gInFlightCount;
		}
		IOLockUnlock(gLock);
		if (contextOut != nullptr) {
			*contextOut = savedContext;
		}
		thread_call_free(found->call);
		IOFree(found, sizeof(ResourceRequest));
		return kOSReturnSuccess;
	}

	// Worker has already started (waiting on lock, rootfs mount, or VFS read).
	// Marking Cancelled ensures it skips the callback and frees the request itself.
	found->state = RequestState::Cancelled;
	IOLockUnlock(gLock);
	if (contextOut != nullptr) {
		*contextOut = savedContext;
	}
	return kOSReturnSuccess;
}

kern_return_t AppleHDAResourceProvider_kern_start(kmod_info_t *, void *) {
	gLock = IOLockAlloc();
	if (gLock == nullptr) {
		return KERN_RESOURCE_SHORTAGE;
	}
	gActiveHead = nullptr;
	gNextTag = hda_resource::kTagBase;
	gInFlightCount = 0;
	gStopping = false;
	return KERN_SUCCESS;
}

kern_return_t AppleHDAResourceProvider_kern_stop(kmod_info_t *, void *) {
	if (gLock == nullptr) {
		return KERN_SUCCESS;
	}
	IOLockLock(gLock);
	if (gInFlightCount > 0 || gActiveHead != nullptr) {
		IOLockUnlock(gLock);
		return KERN_FAILURE;
	}
	gStopping = true;
	IOLock *lock = gLock;
	gLock = nullptr;
	IOLockUnlock(lock);
	IOLockFree(lock);
	return KERN_SUCCESS;
}

} // extern "C"
