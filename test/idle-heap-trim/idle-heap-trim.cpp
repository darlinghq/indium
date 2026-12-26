// SPDX-License-Identifier: MPL-2.0
// Copyright (C) 2026 Lubos Dolezel
//
// Device::pollEvents() has the C library return its free memory once a device that has done work is idle for two
// seconds, with no command buffer begun either, and only once until there is more work.
#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

static std::atomic<unsigned> trims { 0 };
static unsigned failures = 0;

static int countTrim(size_t) {
	++trims;
	return 1;
}

static void expect(bool condition, const char* message) {
	std::printf("%s %s\n", condition ? "PASS" : "FAIL", message);
	if (!condition) {
		++failures;
	}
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
#ifdef __GLIBC__
		expect(Indium::DynamicVK::mallocTrim != nullptr, "malloc_trim is found through the Vulkan loader");
#endif
		Indium::DynamicVK::mallocTrim = countTrim;

		std::atomic<bool> polling { true };
		std::thread poller([&] {
			while (polling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto queue = device->newCommandQueue();
		// work about every 100 ms for longer than the idle time
		for (unsigned i = 0; i < 25; ++i) {
			auto commandBuffer = queue->commandBuffer();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		expect(trims == 0, "no trim while work keeps coming");

		// command buffers that are begun but not committed yet
		for (unsigned i = 0; i < 25; ++i) {
			auto commandBuffer = queue->commandBuffer();
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		expect(trims == 0, "no trim while command buffers are being encoded");

		std::this_thread::sleep_for(std::chrono::milliseconds(5000));
		expect(trims == 1, "one trim once the device is idle");
		std::this_thread::sleep_for(std::chrono::milliseconds(2500));
		expect(trims == 1, "no other trim without more work");

		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
