// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of undefined-weak-functions.metallib (see shadersrc/undefined-weak-functions.ll), which calls a
// function no library defines only when its address is not null. The address of an undefined weak function is null,
// so every thread loads the value itself. Prints SKIP and exits 0 without a Vulkan device.

#include "undefined-weak-functions.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

constexpr uint32_t threads = 8;

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		std::printf("device: %s\n", device->name().c_str());
		// the bounded wait lets the thread see the flag even if the wakeup comes before it waits
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(100000000);
			}
		});
		auto queue = device->newCommandQueue();
		auto library = device->newLibrary(undefined_weak_functions_metallib, undefined_weak_functions_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("guarded_call"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<uint64_t> values(threads);
				for (uint32_t t = 0; t < threads; ++t) {
					values[t] = (uint64_t(t + 1) << 40) | (0x1234 * t);
				}
				auto in = device->newBuffer(values.data(), values.size() * 8, Indium::ResourceOptions::StorageModeShared);
				std::vector<uint64_t> unset(threads, 0xeeeeeeeeeeeeeeeeull);
				auto out = device->newBuffer(unset.data(), unset.size() * 8, Indium::ResourceOptions::StorageModeShared);
				std::vector<uint32_t> unsetFlags(threads, 0xeeeeeeee);
				auto flags = device->newBuffer(unsetFlags.data(), unsetFlags.size() * 4, Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(in, 0, 0);
				encoder->setBuffer(out, 0, 1);
				encoder->setBuffer(flags, 0, 2);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<uint64_t> copied(threads);
				std::memcpy(copied.data(), out->contents(), copied.size() * 8);
				std::vector<uint32_t> took(threads);
				std::memcpy(took.data(), flags->contents(), took.size() * 4);
				for (uint32_t t = 0; t < threads; ++t) {
					report(copied[t] == values[t] && took[t] == 0, "thread " + std::to_string(t) + " loads the value itself, without the call");
				}
			} catch (const std::exception& e) {
				report(false, std::string("exception: ") + e.what());
			}
		}

		keepPollingDevice = false;
		devicePollingThread.join();
	}

	Indium::finit();
	return failures == 0 ? 0 : 1;
}
