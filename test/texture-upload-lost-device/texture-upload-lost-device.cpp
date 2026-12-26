// SPDX-License-Identifier: MPL-2.0
// Copyright (C) 2026 Lubos Dolezel
//
// Losing the Vulkan device while texture uploads are submitted doesn't end the process: the uploads are dropped, and
// the command buffers committed after them complete with an error, which Metal
// reports as MTLCommandBufferStatusError. Reading a texture gives zeros, and textures and buffers can still be made.
#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/command-buffer.private.hpp>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

static void* realSubmit;
static std::atomic<unsigned> refused { 0 };
static unsigned failures = 0;

static VKAPI_ATTR VkResult VKAPI_CALL lostSubmit(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) {
	++refused;
	return VK_ERROR_DEVICE_LOST;
}

static VKAPI_ATTR VkResult VKAPI_CALL lostOldSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) {
	return VK_ERROR_DEVICE_LOST;
}

static VKAPI_ATTR VkResult VKAPI_CALL lostWait(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) {
	return VK_ERROR_DEVICE_LOST;
}

static void expect(bool condition, const char* message) {
	std::printf("%s %s\n", condition ? "PASS" : "FAIL", message);
	if (!condition) {
		++failures;
	}
}

static std::optional<Indium::PrivateCommandBuffer::Error> errorOf(const std::shared_ptr<Indium::CommandBuffer>& commandBuffer) {
	return std::dynamic_pointer_cast<Indium::PrivateCommandBuffer>(commandBuffer)->error();
}

static bool lost(const std::shared_ptr<Indium::CommandBuffer>& commandBuffer) {
	const auto error = errorOf(commandBuffer);
	return error && error->code == Indium::PrivateCommandBuffer::Error::Code::DeviceLost;
}

int main() {
	std::setbuf(stdout, nullptr);
	Indium::init();
	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::puts("SKIP no Vulkan device");
			Indium::finit();
			return 77;
		}
		std::atomic<bool> polling { true };
		std::thread poller([&] {
			while (polling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto queue = device->newCommandQueue();
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 16, 16, false);
		descriptor.usage = Indium::TextureUsage::ShaderRead;
		descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
		auto texture = device->newTexture(descriptor);
		const std::vector<uint8_t> bytes(16 * 16 * 4, 0x5a);
		const auto upload = [&] {
			texture->replaceRegion(Indium::Region::make2D(0, 0, 16, 16), 0, 0, bytes.data(), 16 * 4, 0);
		};

		upload();
		auto before = queue->commandBuffer();
		before->commit();
		before->waitUntilCompleted();
		expect(!errorOf(before), "a command buffer before the loss has no error");

		realSubmit = Indium::DynamicVK::vkQueueSubmit2.pointer;
		Indium::DynamicVK::vkQueueSubmit2.pointer = reinterpret_cast<void*>(lostSubmit);
		upload();
		auto after = queue->commandBuffer();
		after->commit();
		after->waitUntilCompleted();
		expect(refused > 0, "the device is lost during a submission");
		expect(lost(after), "the command buffer after the upload completes with the device-lost error");

		// later uploads are dropped as well
		upload();
		auto later = queue->commandBuffer();
		later->commit();
		later->waitUntilCompleted();
		expect(lost(later), "so does one after another upload");

		void* const realOldSubmit = Indium::DynamicVK::vkQueueSubmit.pointer;
		void* const realWait = Indium::DynamicVK::vkWaitForFences.pointer;
		Indium::DynamicVK::vkQueueSubmit.pointer = reinterpret_cast<void*>(lostOldSubmit);
		Indium::DynamicVK::vkWaitForFences.pointer = reinterpret_cast<void*>(lostWait);
		std::vector<uint8_t> read(16 * 16 * 4, 0xa5);
		texture->getBytes(Indium::Region::make2D(0, 0, 16, 16), 0, 0, read.data(), 16 * 4, 0);
		expect(read == std::vector<uint8_t>(16 * 16 * 4, 0), "reading a texture gives zeros");
		expect(device->newTexture(descriptor) != nullptr, "a texture can still be made");
		expect(device->newBuffer(4096, Indium::ResourceOptions::StorageModePrivate) != nullptr, "and a private buffer");
		Indium::DynamicVK::vkQueueSubmit.pointer = realOldSubmit;
		Indium::DynamicVK::vkWaitForFences.pointer = realWait;
		Indium::DynamicVK::vkQueueSubmit2.pointer = realSubmit;

		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
