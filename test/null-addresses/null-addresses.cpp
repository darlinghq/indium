// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of null-addresses.metallib (see shadersrc/null-addresses.ll), which chooses between device
// addresses and null with a PHI, a select and a loop PHI that starts as null, compares them with null and reads
// through the ones that are not. Checks the values it stores against the same computation on the CPU.
// Prints SKIP and exits 0 without a Vulkan device.

#include "null-addresses.h"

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
constexpr uint32_t limit = 5;

uint32_t input(uint32_t i) {
	return 10 * i + (i % 3 == 1 ? 1 : 0);
}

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
		auto library = device->newLibrary(null_addresses_metallib, null_addresses_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("pick"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<uint32_t> a(threads);
				for (uint32_t i = 0; i < threads; ++i) {
					a[i] = input(i);
				}
				std::vector<uint32_t> unset(threads * 3, 0xeeeeeeee);
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto aBuffer = device->newBuffer(a.data(), a.size() * 4, shared);
				auto outBuffer = device->newBuffer(unset.data(), unset.size() * 4, shared);
				auto nBuffer = device->newBuffer(&limit, sizeof(limit), shared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(aBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->setBuffer(nBuffer, 0, 2);
				encoder->dispatchThreads(Indium::Size { threads, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<uint32_t> out(threads * 3);
				std::memcpy(out.data(), outBuffer->contents(), out.size() * 4);
				bool phi = true, select = true, loop = true;
				for (uint32_t id = 0; id < threads; ++id) {
					uint32_t want0 = (id & 1) ? a[id] : 7;
					uint32_t want1 = id < limit ? a[id] * 2 : 9;
					uint32_t want2 = 1000;
					for (uint32_t i = 0; i < id; ++i) {
						if ((a[i] & 1) == 0) {
							want2 = a[i];
						}
					}
					if (out[id * 3] != want0 || out[id * 3 + 1] != want1 || out[id * 3 + 2] != want2) {
						std::printf("  thread %u: got %u %u %u, expected %u %u %u\n", id, out[id * 3], out[id * 3 + 1], out[id * 3 + 2], want0, want1, want2);
					}
					phi = phi && out[id * 3] == want0;
					select = select && out[id * 3 + 1] == want1;
					loop = loop && out[id * 3 + 2] == want2;
				}
				report(phi, "a PHI of an address and null compares equal to null only when null came in");
				report(select, "a select of an address and null compares unequal to null only for the address");
				report(loop, "a loop PHI that starts as null keeps the last address chosen, or null");
			} catch (const std::exception& e) {
				report(false, e.what());
			}
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
