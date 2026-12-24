// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of int-to-pointer.metallib (see shadersrc/int-to-pointer.ll), which makes device and constant
// addresses from 64-bit integers it reads from a buffer or computes. Prints SKIP and exits 0 without a Vulkan device.

#include "int-to-pointer.h"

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
		auto library = device->newLibrary(int_to_pointer_metallib, int_to_pointer_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("int_to_pointer"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				// the values the table points at: data[2 + t], so the addresses carry an offset
				std::vector<float> data(threads + 2, -1.0f);
				std::vector<float> in(threads);
				for (uint32_t t = 0; t < threads; ++t) {
					data[2 + t] = float(t) * 10.0f;
					in[t] = 0.5f + float(t);
				}
				auto dataBuffer = device->newBuffer(data.data(), data.size() * 4, Indium::ResourceOptions::StorageModeShared);
				std::vector<uint64_t> table(threads);
				for (uint32_t t = 0; t < threads; ++t) {
					table[t] = dataBuffer->gpuAddress() + 4 * (2 + t);
				}
				auto tableBuffer = device->newBuffer(table.data(), table.size() * 8, Indium::ResourceOptions::StorageModeShared);
				auto inBuffer = device->newBuffer(in.data(), in.size() * 4, Indium::ResourceOptions::StorageModeShared);
				std::vector<float> unset(threads, -100.0f);
				auto out = device->newBuffer(unset.data(), unset.size() * 4, Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(tableBuffer, 0, 0);
				encoder->setBuffer(inBuffer, 0, 1);
				encoder->setBuffer(out, 0, 2);
				encoder->useResource(dataBuffer, Indium::ResourceUsage::Read);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<float> result(threads);
				std::memcpy(result.data(), out->contents(), result.size() * 4);
				for (uint32_t t = 0; t < threads; ++t) {
					float expected = data[2 + t] + in[t];
					report(result[t] == expected, "thread " + std::to_string(t) + " reads through the addresses it made: " + std::to_string(result[t]) + ", expected " + std::to_string(expected));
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
