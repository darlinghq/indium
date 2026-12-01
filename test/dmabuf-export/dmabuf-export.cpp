// Copyright (C) 2026 Lubos Dolezel
//
// DMABufImage, SemaphoreExportKind::SyncFd and PrivateDevice::exportSemaphoreSyncFd()/importSemaphoreSyncFd(): what a
// compositor that is not Vulkan needs to show a drawable without copying it through the CPU.
//
// Checks, per format the device exports: the importer's modifier list is intersected with Vulkan's (an empty or
// unrelated list is a clean error with a reason, never a crash), the exported fd/fourcc/modifier/pitch/size describe a
// real image, a submission that renders into the image signals a sync file that completes, and for a linear image the
// bytes read through the DMA-BUF after that sync file are what the GPU wrote. Then the reverse direction: a sync file
// imported into a semaphore that the next submission waits on. Prints SKIP when the device cannot export.
//
// Run on any Vulkan driver, e.g. VK_ICD_FILENAMES=.../lvp_icd.json or the Asahi driver.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dmabuf-export.private.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <fcntl.h>
#ifndef F_DUPFD_QUERY
#define F_DUPFD_QUERY 1027
#endif
#include <linux/dma-buf.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace Indium;

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

constexpr uint64_t modifierLinear = 0;
constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

// Records, submits and waits for one command buffer that transitions `image`, clears it to `color`, and releases it
// to the external queue family. Signals `signal` (if any) and waits for `wait` (if any). Returns false on failure.
bool clearImage(const std::shared_ptr<PrivateDevice>& device, VkImage image, const float color[4], VkSemaphore wait, VkSemaphore signal, bool waitForFence) {
	auto vkDevice = device->device();
	VkCommandBuffer commands = VK_NULL_HANDLE;
	{
		std::lock_guard lock(device->oneshotCommandPoolMutex());
		VkCommandBufferAllocateInfo allocate {};
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = device->oneshotCommandPool();
		allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocate.commandBufferCount = 1;
		if (DynamicVK::vkAllocateCommandBuffers(vkDevice, &allocate, &commands) != VK_SUCCESS) {
			return false;
		}
		VkCommandBufferBeginInfo begin {};
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		DynamicVK::vkBeginCommandBuffer(commands, &begin);

		VkImageMemoryBarrier barrier {};
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier.srcAccessMask = 0;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = image;
		barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		DynamicVK::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

		VkClearColorValue value {};
		std::memcpy(value.float32, color, sizeof(value.float32));
		DynamicVK::vkCmdClearColorImage(commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &barrier.subresourceRange);

		// release to the consumer outside Vulkan
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = 0;
		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.srcQueueFamilyIndex = *device->graphicsQueueFamilyIndex();
		// EXTERNAL: the consumer is another API on the same driver (GL through EGL); FOREIGN_EXT is for consumers outside the
		// driver and needs VK_EXT_queue_family_foreign, which Indium does not enable
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		DynamicVK::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		DynamicVK::vkEndCommandBuffer(commands);
	}

	VkFence fence = VK_NULL_HANDLE;
	VkFenceCreateInfo fenceInfo {};
	fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	DynamicVK::vkCreateFence(vkDevice, &fenceInfo, nullptr, &fence);

	VkSemaphoreSubmitInfo waitInfo {};
	waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
	waitInfo.semaphore = wait;
	waitInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	VkSemaphoreSubmitInfo signalInfo {};
	signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
	signalInfo.semaphore = signal;
	signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	VkCommandBufferSubmitInfo commandInfo {};
	commandInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
	commandInfo.commandBuffer = commands;
	VkSubmitInfo2 submit {};
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
	submit.waitSemaphoreInfoCount = wait != VK_NULL_HANDLE;
	submit.pWaitSemaphoreInfos = &waitInfo;
	submit.commandBufferInfoCount = 1;
	submit.pCommandBufferInfos = &commandInfo;
	submit.signalSemaphoreInfoCount = signal != VK_NULL_HANDLE;
	submit.pSignalSemaphoreInfos = &signalInfo;

	VkResult status;
	{
		std::lock_guard lock(device->graphicsQueueMutex());
		status = DynamicVK::vkQueueSubmit2(device->graphicsQueue(), 1, &submit, fence);
	}
	bool ok = status == VK_SUCCESS;
	if (ok && waitForFence) {
		ok = DynamicVK::vkWaitForFences(vkDevice, 1, &fence, VK_TRUE, 5ull * 1000 * 1000 * 1000) == VK_SUCCESS;
	}
	// The fence is only destroyed once the work is done; when the caller does not wait, the sync file tells and the
	// fence is left to the process exit (a test).
	if (waitForFence || !ok) {
		DynamicVK::vkDestroyFence(vkDevice, fence, nullptr);
		std::lock_guard lock(device->oneshotCommandPoolMutex());
		DynamicVK::vkFreeCommandBuffers(vkDevice, device->oneshotCommandPool(), 1, &commands);
	}
	return ok;
}

bool syncFileCompletes(int fd) {
	if (fd < 0) {
		return true;
	}
	pollfd p { fd, POLLIN, 0 };
	return poll(&p, 1, 5000) == 1 && (p.revents & POLLIN);
}

// Reads the first pixel of a linear DMA-BUF (4 bytes per pixel formats only). Returns false when it cannot be mapped.
bool readFirstPixel(const DMABufImage::Export& exported, uint8_t out[4]) {
	void* mapped = mmap(nullptr, exported.size, PROT_READ, MAP_SHARED, exported.fd, 0);
	if (mapped == MAP_FAILED) {
		return false;
	}
	dma_buf_sync sync { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
	ioctl(exported.fd, DMA_BUF_IOCTL_SYNC, &sync);
	std::memcpy(out, static_cast<uint8_t*>(mapped) + exported.offset, 4);
	sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
	ioctl(exported.fd, DMA_BUF_IOCTL_SYNC, &sync);
	munmap(mapped, exported.size);
	return true;
}

const char* formatName(VkFormat format) {
	switch (format) {
		case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8";
		case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8";
		case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16F";
		case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_sRGB";
		case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_sRGB";
		default: return "?";
	}
}

bool fdIsOpen(int fd) {
	return fcntl(fd, F_GETFD) >= 0;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	{
		auto device = std::static_pointer_cast<PrivateDevice>(createSystemDefaultDevice());
		if (!device) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		const bool supported = device->supportsDMABufExport();
		std::printf("INFO %s, DMA-BUF export %s\n", device->name().c_str(), supported ? "supported" : "unsupported");
		report(!device->logicalDeviceCreated(), "supportsDMABufExport() creates no Vulkan device");
		if (!supported) {
			std::string why;
			DMABufImage::Descriptor d;
			d.format = VK_FORMAT_B8G8R8A8_UNORM; d.width = d.height = 16; d.usage = usage; d.modifiers = { modifierLinear };
			report(DMABufImage::create(device, d, &why) == nullptr && !why.empty(), "an unsupported device returns nullptr with a reason");
			std::printf("SKIP the device cannot export DMA-BUFs: %s\n", why.c_str());
			device.reset();
			Indium::finit();
			return failures ? 1 : 0;
		}

		// clean errors
		{
			std::string why;
			DMABufImage::Descriptor d;
			d.format = VK_FORMAT_B8G8R8A8_UNORM; d.width = 64; d.height = 64; d.usage = usage;
			report(DMABufImage::create(device, d, &why) == nullptr && why.find("no DRM format modifiers") != std::string::npos, "an empty modifier list is a clean error");
			d.modifiers = { 0x00ffffffffffffffull };
			why.clear();
			report(DMABufImage::create(device, d, &why) == nullptr && why.find("no DRM format modifier is both") != std::string::npos, "a modifier list without a common modifier is a clean error");
			std::printf("INFO reason: %s\n", why.c_str());
			d.modifiers = { modifierLinear };
			d.format = VK_FORMAT_R8_UNORM;
			why.clear();
			report(DMABufImage::create(device, d, &why) == nullptr && !why.empty(), "a format without a DRM fourcc is a clean error");
			d.format = VK_FORMAT_B8G8R8A8_UNORM;
			d.width = 0;
			why.clear();
			report(DMABufImage::create(device, d, &why) == nullptr && !why.empty(), "a zero size is a clean error");
			report(DMABufImage::exportableModifiers(device, VK_FORMAT_D32_SFLOAT, usage, 64, 64).empty(), "a format that cannot be a color attachment has no modifiers");
			d.width = d.height = 1u << 30;
			d.modifiers = DMABufImage::exportableModifiers(device, VK_FORMAT_B8G8R8A8_UNORM, usage, 64, 64);
			why.clear();
			report(DMABufImage::create(device, d, &why) == nullptr && !why.empty(), "an image beyond the device's limits is a clean error");
			std::printf("INFO reason: %s\n", why.c_str());
		}

		const VkFormat formats[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB };
		const uint32_t expectedFourcc[] = { 0x34325241 /* AR24 */, 0x34324241 /* AB24 */, 0x48344241 /* AB4H */, 0x34324241, 0x34325241 };
		const uint32_t bytesPerPixel[] = { 4, 4, 8, 4, 4 };
		const uint32_t sizes[][2] = { { 1, 1 }, { 61, 23 }, { 1280, 720 } };

		for (size_t f = 0; f < 5; ++f) {
			for (const auto& size: sizes) {
				char name[128];
				std::snprintf(name, sizeof(name), "%s %ux%u", formatName(formats[f]), size[0], size[1]);

				auto offered = DMABufImage::exportableModifiers(device, formats[f], usage, size[0], size[1]);
				if (offered.empty()) {
					std::printf("SKIP %s: Vulkan exports no modifier\n", name);
					continue;
				}
				DMABufImage::Descriptor d;
				d.format = formats[f]; d.width = size[0]; d.height = size[1]; d.usage = usage; d.modifiers = offered;
				std::string why;
				auto image = DMABufImage::create(device, d, &why);
				if (!image) {
					std::printf("SKIP %s: %s\n", name, why.c_str());
					continue;
				}
				const auto& e = image->exported();
				char what[256];
				std::snprintf(what, sizeof(what), "%s: fd, fourcc %08x, modifier %llx (of %zu), pitch %u, offset %u, size %llu", name, e.fourcc, (unsigned long long)e.modifier, offered.size(), e.pitch, e.offset, (unsigned long long)e.size);
				report(fdIsOpen(e.fd) && e.fourcc == expectedFourcc[f]
					&& std::find(offered.begin(), offered.end(), e.modifier) != offered.end()
					&& e.pitch >= size[0] * bytesPerPixel[f]
					&& e.size >= e.offset + uint64_t(e.pitch) * (size[1] - 1) + size[0] * bytesPerPixel[f], what);

				// render, signal a sync file, wait for it
				auto render = device->getWrappedBinarySemaphore(SemaphoreExportKind::SyncFd);
				const float color[4] = { 0.0f, 0.5f, 1.0f, 1.0f };
				report(clearImage(device, image->image(), color, VK_NULL_HANDLE, render->semaphore, false), "a submission that renders into the image signals the semaphore");
				int syncFd = -2;
				report(device->exportSemaphoreSyncFd(render->semaphore, syncFd) && syncFd >= -1, "the semaphore's signal exports as a sync file");
				report(syncFileCompletes(syncFd), "the sync file completes");
				if (syncFd >= 0) {
					close(syncFd);
				}
			}
		}

		// bytes through the DMA-BUF, for a linear image
		{
			DMABufImage::Descriptor d;
			d.format = VK_FORMAT_B8G8R8A8_UNORM; d.width = 64; d.height = 8; d.usage = usage; d.modifiers = { modifierLinear };
			std::string why;
			auto image = DMABufImage::create(device, d, &why);
			if (!image) {
				std::printf("SKIP linear readback: %s\n", why.c_str());
			} else {
				report(image->exported().modifier == modifierLinear, "a linear-only list gives a linear image");
				auto render = device->getWrappedBinarySemaphore(SemaphoreExportKind::SyncFd);
				const float color[4] = { 0.0f, 0.5f, 1.0f, 1.0f };
				bool submitted = clearImage(device, image->image(), color, VK_NULL_HANDLE, render->semaphore, false);
				int syncFd = -2;
				bool exported = submitted && device->exportSemaphoreSyncFd(render->semaphore, syncFd);
				bool done = exported && syncFileCompletes(syncFd);
				if (syncFd >= 0) {
					close(syncFd);
				}
				uint8_t pixel[4] = {};
				if (!done) {
					report(false, "linear readback: the render did not complete");
				} else if (!readFirstPixel(image->exported(), pixel)) {
					std::printf("SKIP linear readback: the DMA-BUF cannot be mapped\n");
				} else {
					char what[96];
					std::snprintf(what, sizeof(what), "the DMA-BUF holds what the GPU wrote (bytes %02x %02x %02x %02x)", pixel[0], pixel[1], pixel[2], pixel[3]);
					// B8G8R8A8: byte 0 is blue (1.0), byte 1 green (0.5 -> 0x7f or 0x80), byte 2 red, byte 3 alpha
					report(pixel[0] == 0xff && (pixel[1] == 0x80 || pixel[1] == 0x7f) && pixel[2] == 0x00 && pixel[3] == 0xff, what);
				}
			}
		}

		// the reverse direction: a sync file from one submission is waited for by the next
		{
			DMABufImage::Descriptor d;
			d.format = VK_FORMAT_B8G8R8A8_UNORM; d.width = 16; d.height = 16; d.usage = usage;
			d.modifiers = DMABufImage::exportableModifiers(device, d.format, usage, 16, 16);
			auto image = DMABufImage::create(device, d, nullptr);
			if (!image) {
				std::printf("SKIP sync file import: no image\n");
			} else {
				auto first = device->getWrappedBinarySemaphore(SemaphoreExportKind::SyncFd);
				const float red[4] = { 1, 0, 0, 1 };
				const float green[4] = { 0, 1, 0, 1 };
				bool ok = clearImage(device, image->image(), red, VK_NULL_HANDLE, first->semaphore, false);
				int fd = -2;
				ok = ok && device->exportSemaphoreSyncFd(first->semaphore, fd);
				report(ok, "a sync file to hand back");
				auto wait = device->getWrappedBinarySemaphore();
				// a duplicate of the descriptor tells whether the import took (closed) the original: fcntl(F_DUPFD_QUERY) is 1 only
				// while both numbers still name the same open file, whatever a driver thread opens in between
				int canary = fd >= 0 ? dup(fd) : -1;
				report(ok && device->importSemaphoreSyncFd(wait->semaphore, fd), "a sync file imports into a semaphore");
				report(canary < 0 || fcntl(canary, F_DUPFD_QUERY, fd) != 1, "a successful import takes the sync file's fd");
				if (canary >= 0) {
					close(canary);
				}
				report(ok && clearImage(device, image->image(), green, wait->semaphore, VK_NULL_HANDLE, true), "a submission waits on the imported semaphore and completes");

				// -1 is a signalled payload
				auto signalled = device->getWrappedBinarySemaphore();
				report(device->importSemaphoreSyncFd(signalled->semaphore, -1), "importing -1 (already signalled) works");
				report(clearImage(device, image->image(), green, signalled->semaphore, VK_NULL_HANDLE, true), "a submission waits on a signalled import and completes");
			}
		}

		device.reset();
	}
	Indium::finit();

	std::fflush(stdout);
	return failures ? 1 : 0;
}
