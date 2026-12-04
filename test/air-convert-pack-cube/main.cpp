// Copyright (C) 2026 Lubos Dolezel
//
// Translates, validates with spirv-val, and runs AIR kernels exercising convert-to-bool,
// air.pack.*, and cube/cube-array read/write + size queries.

#include "harness.hpp"

#include <cstdio>
#include <thread>

namespace AirTest {
unsigned failures = 0;
}

int main(int argc, char** argv) {
	const char* spirvVal = argc > 1 ? argv[1] : "";

	if (!Iridium::init()) {
		std::fprintf(stderr, "Iridium::init() failed\n");
		return 1;
	}
	AirTest::runConvertAndPackTranslationTests(spirvVal);
	AirTest::runCubeTranslationTests(spirvVal);

	Indium::init(nullptr, 0, false);
	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no Vulkan device for execution checks\n");
		} else {
			auto device = Indium::createSystemDefaultDevice();
			std::printf("device: %s\n", device->name().c_str());
			bool keepPolling = true;
			std::thread pollingThread([&]() {
				while (keepPolling) {
					device->pollEvents(UINT64_MAX);
				}
			});
			auto queue = device->newCommandQueue();

			AirTest::runConvertAndPackGpuTests(*device, *queue);
			AirTest::runCubeGpuTests(*device, *queue);

			keepPolling = false;
			device->wakeupEventLoop();
			pollingThread.join();
		}
	}
	Indium::finit();

	return AirTest::failures ? 1 : 0;
}
