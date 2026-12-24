// Copyright (C) 2026 Lubos Dolezel
//
// Runs each kernel of local-object-steps.metallib once with the index 1 and checks what it wrote (see
// shadersrc/local-object-steps.ll for what each computes).
// Prints SKIP and exits 0 without a Vulkan device.

#include "local-object-steps.h"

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
		auto library = device->newLibrary(local_object_steps_metallib, local_object_steps_metallib_len);
		report(library != nullptr, "the library loads");

		auto run = [&](const char* kernel, std::vector<float> expected, const std::string& what) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				float in[16];
				for (int i = 0; i < 16; ++i) {
					in[i] = static_cast<float>(i + 1);
				}
				uint32_t index[2] = { 1, 0 };
				const float marker = 7.5f;
				std::memcpy(&index[1], &marker, sizeof(marker));
				std::vector<float> out(12, -1.0f);
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto inBuffer = device->newBuffer(in, sizeof(in), shared);
				auto indexBuffer = device->newBuffer(index, sizeof(index), shared);
				auto outBuffer = device->newBuffer(out.data(), out.size() * sizeof(float), shared);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(inBuffer, 0, 0);
				encoder->setBuffer(indexBuffer, 0, 1);
				encoder->setBuffer(outBuffer, 0, 2);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				std::memcpy(out.data(), outBuffer->contents(), out.size() * sizeof(float));
				expected.resize(out.size(), -1.0f);
				bool ok = out == expected;
				for (size_t i = 0; i < out.size() && !ok; ++i) {
					if (out[i] != expected[i]) {
						std::printf("  %s: float %zu is %g, expected %g\n", kernel, i, out[i], expected[i]);
						break;
					}
				}
				report(ok, std::string(kernel) + ": " + what);
			} catch (const std::exception& e) {
				report(false, std::string(kernel) + ": " + e.what());
			}
		};

		if (library) {
			run("copy_span", { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 }, "a copy from an element of a local array goes on into the elements after it");
			run("element_steps", { 3, 4 }, "a pointer to an element of a local array is stepped by elements and by bytes");
			run("member_steps", { 10, 7, 8 }, "a pointer to a member of an element is stepped to the same member of the next element and to the next member");
			run("local_addresses", { 7.5f }, "an address stored in a local array is read back and used");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
