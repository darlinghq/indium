// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of one-component-vectors.metallib (see shadersrc/one-component-vectors.ll), which computes with
// vectors of one component, and checks the values it stores. Prints SKIP and exits 0 without a Vulkan device.

#include "one-component-vectors.h"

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

uint32_t bitsOf(float value) {
	uint32_t bits;
	std::memcpy(&bits, &value, sizeof(bits));
	return bits;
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
		auto library = device->newLibrary(one_component_vectors_metallib, one_component_vectors_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("one"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				const float input[3] = { 2.0f, 10.0f, 20.0f };
				const float unsetFloats[4] = { -1, -1, -1, -1 };
				const uint32_t unsetBits[2] = { 0xeeeeeeee, 0xeeeeeeee };
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto inBuffer = device->newBuffer(input, sizeof(input), shared);
				auto outBuffer = device->newBuffer(unsetFloats, sizeof(unsetFloats), shared);
				auto bitsBuffer = device->newBuffer(unsetBits, sizeof(unsetBits), shared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(inBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->setBuffer(bitsBuffer, 0, 2);
				encoder->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				float out[4];
				uint32_t bits[2];
				std::memcpy(out, outBuffer->contents(), sizeof(out));
				std::memcpy(bits, bitsBuffer->contents(), sizeof(bits));
				if (out[0] != 23.5f || out[1] != 13.5f || out[2] != 3.5f || out[3] != 23.5f || bits[0] != bitsOf(3.5f) || bits[1] != bitsOf(2.0f)) {
					std::printf("  stored %g %g %g %g, bits 0x%08x 0x%08x\n", out[0], out[1], out[2], out[3], bits[0], bits[1]);
				}
				report(out[0] == 23.5f, "a two-component vector narrowed to one component keeps the chosen element");
				report(out[1] == 13.5f, "a one-component vector widened by shufflevector repeats its element");
				report(out[2] == 3.5f && out[3] == 23.5f, "two one-component vectors shuffled into a two-component one");
				report(bits[0] == bitsOf(3.5f) && bits[1] == bitsOf(2.0f), "bitcasts to and from one-component vectors keep the bits");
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
