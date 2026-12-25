// Copyright (C) 2026 Lubos Dolezel
//
// Runs each kernel of local-object-bytes.metallib once and checks the words it wrote (see
// shadersrc/local-object-bytes.ll for what each computes).
// Prints SKIP and exits 0 without a Vulkan device.

#include "local-object-bytes.h"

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
		auto library = device->newLibrary(local_object_bytes_metallib, local_object_bytes_metallib_len);
		report(library != nullptr, "the library loads");

		auto run = [&](const char* kernel, std::vector<uint32_t> expected, const std::string& what) {
			try {
				auto function = library->newFunction(kernel);
				auto pipeline = function ? device->newComputePipelineState(function) : nullptr;
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				uint32_t in[4] = { 0x44332211, 0x40003C00, 0x3FC00000, 0 };
				std::vector<uint32_t> out(4, 0xdeadbeef);
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto inBuffer = device->newBuffer(in, sizeof(in), shared);
				auto outBuffer = device->newBuffer(out.data(), out.size() * sizeof(uint32_t), shared);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(inBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				std::memcpy(out.data(), outBuffer->contents(), out.size() * sizeof(uint32_t));
				expected.resize(out.size(), 0xdeadbeef);
				bool ok = out == expected;
				for (size_t i = 0; i < out.size() && !ok; ++i) {
					if (out[i] != expected[i]) {
						std::printf("  %s: word %zu is 0x%08x, expected 0x%08x\n", kernel, i, out[i], expected[i]);
						break;
					}
				}
				report(ok, std::string(kernel) + ": " + what);
			} catch (const std::exception& e) {
				report(false, std::string(kernel) + ": " + e.what());
			}
		};

		if (library) {
			run("bytes_as_int", { 0x44332211 }, "four bytes of a local array read as one int");
			run("halves_as_int", { 0x40003C00 }, "a local array of two halves read as one int");
			run("mixed_as_vector", { 0x44332211, 0x3FC00000 }, "a local struct of two shorts and a float read as two ints");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
