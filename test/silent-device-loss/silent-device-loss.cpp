// SPDX-License-Identifier: MPL-2.0
// Copyright (C) 2026 Lubos Dolezel
//
// A driver may not say on its own that the device was lost: after a GPU fault, NVIDIA's proprietary driver answers
// waits for timeline semaphores with a timeout and queries with the old value, until a submission or a wait for a
// fence fails. Nothing may hang then: command buffers complete with an error and waits for events end.
// Here the submissions of command buffers succeed but do nothing, and only vkQueueSubmit() reports the loss.
// Before that: work that merely takes long, or waits for an event, isn't taken for a loss, and there is never more than
// one check on the queue. The compute module is that of test/hazard-tracking; its `step` kernel makes every element x
// into 3x + 1.
#include "compute-spv.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/command-buffer.private.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>

static std::atomic<unsigned> checks { 0 };
// checks submitted and not yet seen done, and the most there were
static std::atomic<int> outstanding { 0 }, mostOutstanding { 0 };
static PFN_vkQueueSubmit realSubmit;
static PFN_vkResetFences realReset;
static unsigned failures = 0;

static VKAPI_ATTR VkResult VKAPI_CALL countedSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* infos, VkFence fence) {
	++checks;
	mostOutstanding = std::max<int>(mostOutstanding, ++outstanding);
	return realSubmit(queue, count, infos, fence);
}

static VKAPI_ATTR VkResult VKAPI_CALL countedReset(VkDevice device, uint32_t count, const VkFence* fences) {
	--outstanding;
	return realReset(device, count, fences);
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

// Runs `step` over the buffer `times` times in one command buffer; returns the seconds it took.
static double compute(const std::shared_ptr<Indium::CommandQueue>& queue, const std::shared_ptr<Indium::ComputePipelineState>& pipeline,
	const std::shared_ptr<Indium::Buffer>& buffer, size_t times, bool& failed) {
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(buffer, 0, 0);
	for (size_t i = 0; i < times; ++i) {
		encoder->dispatchThreadgroups(Indium::Size { buffer->length() / 4 / 64, 1, 1 }, Indium::Size { 64, 1, 1 });
	}
	encoder->endEncoding();
	const auto start = std::chrono::steady_clock::now();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	failed = !!std::dynamic_pointer_cast<Indium::PrivateCommandBuffer>(commandBuffer)->error();
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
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
		if (!Indium::DynamicVK::vkQueueSubmit.isAvailable() || !Indium::DynamicVK::vkResetFences.isAvailable()) { // the first use would replace the pointer
			return 1;
		}
		realSubmit = reinterpret_cast<PFN_vkQueueSubmit>(Indium::DynamicVK::vkQueueSubmit.pointer);
		Indium::DynamicVK::vkQueueSubmit.pointer = reinterpret_cast<void*>(countedSubmit);
		realReset = reinterpret_cast<PFN_vkResetFences>(Indium::DynamicVK::vkResetFences.pointer);
		Indium::DynamicVK::vkResetFences.pointer = reinterpret_cast<void*>(countedReset);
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

		// about four seconds of healthy compute work in one command buffer
		Indium::LibraryReflection reflection;
		auto& function = reflection.functions["step"];
		function.functionType = Indium::FunctionType::Kernel;
		function.bindings.push_back(Indium::BindingDescriptor { 0, 0, SIZE_MAX, Indium::BindingType::Buffer, Indium::TextureAccessType::Sample });
		std::string libraryError;
		auto library = device->newLibrary(compute_spv, compute_spv_len, reflection, &libraryError);
		auto pipeline = device->newComputePipelineState(library->newFunction("step"));
		constexpr size_t elements = 1 << 20;
		auto numbers = device->newBuffer(elements * 4, Indium::ResourceOptions::StorageModeShared);
		auto data = static_cast<uint32_t*>(numbers->contents());
		std::fill_n(data, elements, 0u);
		bool failed = false;
		size_t times = 100;
		const double sample = compute(queue, pipeline, numbers, times, failed);
		const size_t more = std::clamp<size_t>(static_cast<size_t>(4.0 / (sample / times)), 50, 60000);
		checks = 0;
		const double seconds = compute(queue, pipeline, numbers, more, failed);
		times += more;
		std::printf("     %zu dispatches in %.3f s, %u checks\n", more, seconds, checks.load());
		expect(!failed, "a long command buffer completes without an error");
		uint32_t expected = 0;
		for (size_t i = 0; i < times; ++i) {
			expected = expected * 3 + 1;
		}
		expect(std::all_of(data, data + elements, [&](uint32_t x) { return x == expected; }), "and its results are right");
		expect(mostOutstanding == 1, "there is never more than one check on the queue");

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
		Indium::DynamicVK::vkResetFences.pointer = reinterpret_cast<void*>(realReset);

		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
