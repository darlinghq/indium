// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#include <indium/indium.hpp>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <thread>

namespace {
	unsigned failures;

	uint64_t hostTime()
	{
		timespec time {};
		clock_gettime(CLOCK_MONOTONIC, &time);
		return static_cast<uint64_t>(time.tv_sec) * 1000000000ull + static_cast<uint64_t>(time.tv_nsec);
	}

	void check(bool condition, const char* message)
	{
		std::printf("%s %s\n", condition ? "PASS" : "FAIL", message);
		failures += !condition;
	}

	struct Measurement {
		uint64_t hostStart;
		uint64_t hostEnd;
		uint64_t gpuStart;
		uint64_t gpuEnd;
	};

	Measurement run(const std::shared_ptr<Indium::CommandQueue>& queue,
	                const std::shared_ptr<Indium::Buffer>& buffer, unsigned fills)
	{
		auto command = queue->commandBuffer();
		auto event = fills > 1 ? queue->device()->newEvent() : nullptr;
		auto blit = command->blitCommandEncoder();
		for (unsigned i = 0; i < fills; ++i) {
			if (event && i == fills / 2) {
				blit->endEncoding();
				command->encodeSignalEvent(event, 1);
				blit = command->blitCommandEncoder();
			}
			blit->fillBuffer(buffer, { 0, buffer->length() }, static_cast<uint8_t>(i));
		}
		blit->endEncoding();
		check(!command->gpuTimeRange(nullptr, nullptr), "GPU timestamps are unavailable before completion");
		Measurement measurement {};
		measurement.hostStart = hostTime();
		command->commit();
		command->waitUntilCompleted();
		measurement.hostEnd = hostTime();
		check(command->gpuTimeRange(&measurement.gpuStart, &measurement.gpuEnd),
		      "a completed command buffer reports GPU timestamps");
		return measurement;
	}
}

int main()
{
	Indium::init();
	int result = 0;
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
		auto buffer = device->newBuffer(8u << 20, Indium::ResourceOptions::StorageModePrivate);
		auto shortWork = run(queue, buffer, 1);
		auto longWork = run(queue, buffer, 64);

		check(shortWork.hostStart <= shortWork.gpuStart && shortWork.gpuStart <= shortWork.gpuEnd &&
		      shortWork.gpuEnd <= shortWork.hostEnd,
		      "the short GPU interval lies inside its host commit-to-completion interval");
		check(longWork.hostStart <= longWork.gpuStart && longWork.gpuStart <= longWork.gpuEnd &&
		      longWork.gpuEnd <= longWork.hostEnd,
		      "the long GPU interval lies inside its host commit-to-completion interval");
		check(longWork.gpuEnd - longWork.gpuStart > shortWork.gpuEnd - shortWork.gpuStart,
		      "more GPU work has a longer GPU timestamp interval");

		if (device->supportsCounterSampling(Indium::CounterSamplingPoint::AtBlitBoundary)) {
			Indium::CounterSampleBufferDescriptor descriptor;
			descriptor.counterSetName = Indium::counterSetTimestamp;
			descriptor.sampleCount = 2;
			auto samples = device->newCounterSampleBuffer(descriptor);
			check(samples != nullptr, "a device with blit counter support allocates two samples");
			if (samples) {
				auto command = queue->commandBuffer();
				Indium::BlitPassDescriptor pass;
				pass.sampleBufferAttachments[0] = { samples, 0, 1 };
				auto blit = command->blitCommandEncoder(pass);
				blit->fillBuffer(buffer, { 0, buffer->length() }, 0);
				blit->endEncoding();
				command->commit();
				command->waitUntilCompleted();
				uint64_t gpuStart = 0, gpuEnd = 0;
				check(command->gpuTimeRange(&gpuStart, &gpuEnd) && gpuStart <= gpuEnd,
				      "command-buffer GPU timing works with explicit counter samples");
				const auto bytes = samples->resolveCounterRange({ 0, 2 });
				uint64_t counters[2] {};
				if (bytes.size() == sizeof(counters)) {
					std::memcpy(counters, bytes.data(), sizeof(counters));
				}
				check(counters[0] > 0 && counters[1] >= counters[0],
				      "both explicit blit counter samples remain available");
			}
		}

		polling = false;
		device->wakeupEventLoop();
		poller.join();
		result = failures ? 1 : 0;
	}
	Indium::finit();
	return result;
}
