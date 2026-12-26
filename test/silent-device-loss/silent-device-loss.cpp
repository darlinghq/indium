// SPDX-License-Identifier: MPL-2.0
// Copyright (C) 2026 Lubos Dolezel
//
// A driver may not say on its own that the device was lost: after a GPU fault, NVIDIA's proprietary driver answers
// waits for timeline semaphores with a timeout and queries with the old value, until a submission or a wait for a
// fence fails. Nothing may hang then: command buffers complete with an error and waits for events end.
// Here the submissions of command buffers succeed but do nothing, and only vkQueueSubmit() reports the loss.
// Before that: work that merely takes long, or waits for an event, isn't taken for a loss.
#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/command-buffer.private.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>

static std::atomic<unsigned> checks { 0 };
static PFN_vkQueueSubmit realSubmit;
static unsigned failures = 0;

static VKAPI_ATTR VkResult VKAPI_CALL countedSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* infos, VkFence fence) {
	++checks;
	return realSubmit(queue, count, infos, fence);
}

static VKAPI_ATTR VkResult VKAPI_CALL ignoredSubmit(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) {
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL lostSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) {
	return VK_ERROR_DEVICE_LOST;
}

static void expect(bool condition, const char* message) {
	std::printf("%s %s\n", condition ? "PASS" : "FAIL", message);
	if (!condition) {
		++failures;
	}
}

static bool lost(const std::shared_ptr<Indium::CommandBuffer>& commandBuffer) {
	const auto error = std::dynamic_pointer_cast<Indium::PrivateCommandBuffer>(commandBuffer)->error();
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
		auto event = device->newSharedEvent();

		// a command buffer that waits for the host for longer than the first checks take
		if (!Indium::DynamicVK::vkQueueSubmit.isAvailable()) { // the first use would replace the pointer
			return 1;
		}
		realSubmit = reinterpret_cast<PFN_vkQueueSubmit>(Indium::DynamicVK::vkQueueSubmit.pointer);
		Indium::DynamicVK::vkQueueSubmit.pointer = reinterpret_cast<void*>(countedSubmit);
		auto waiting = queue->commandBuffer();
		waiting->encodeWaitForEvent(event, 1);
		waiting->encodeSignalEvent(event, 2);
		waiting->commit();
		std::thread signaler([&] {
			std::this_thread::sleep_for(std::chrono::milliseconds(800));
			event->setSignaledValue(1);
		});
		expect(event->waitUntilSignaledValue(2, 10000), "the event is signaled after a long wait");
		signaler.join();
		waiting->waitUntilCompleted();
		expect(!lost(waiting), "a command buffer that takes long completes without an error");
		expect(checks > 0, "the device was checked meanwhile");

		// an idle device isn't checked
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		checks = 0;
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		expect(checks == 0, "an idle device is not checked");

		void* const realSubmit2 = Indium::DynamicVK::vkQueueSubmit2.pointer;
		Indium::DynamicVK::vkQueueSubmit2.pointer = reinterpret_cast<void*>(ignoredSubmit);
		Indium::DynamicVK::vkQueueSubmit.pointer = reinterpret_cast<void*>(lostSubmit);
		auto never = queue->commandBuffer();
		never->encodeSignalEvent(event, 3);
		never->commit();
		expect(!event->waitUntilSignaledValue(3, 10000), "the wait for an event that never comes ends");
		never->waitUntilCompleted();
		expect(lost(never), "the command buffer completes with the device-lost error");
		auto later = queue->commandBuffer();
		later->commit();
		later->waitUntilCompleted();
		expect(lost(later), "so does a later one");
		Indium::DynamicVK::vkQueueSubmit.pointer = reinterpret_cast<void*>(realSubmit);
		Indium::DynamicVK::vkQueueSubmit2.pointer = realSubmit2;

		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
