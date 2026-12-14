// Copyright (C) 2026 Darling Developers
//
// Runs the kernels in float-to-bool.metallib, which convert floating point to booleans (AIR's i1)
// with fptoui and fptosi, and compares each result with the conversion as LLVM defines it, computed
// here on the host: truncate toward zero, then non-zero is true.
// Prints SKIP and exits 0 without a Vulkan device.

#include "float-to-bool.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cmath>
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

// Runs `kernel` with one thread per input value and returns `slots` results per thread.
std::vector<int32_t> run(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* kernel, const std::vector<int32_t>& input, size_t slots) {
	auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
	if (!pipeline) {
		throw std::runtime_error(std::string(kernel) + " did not load");
	}
	std::vector<int32_t> poison(input.size() * slots);
	std::memset(poison.data(), 0xA5, poison.size() * sizeof(int32_t));
	auto in = device->newBuffer(input.data(), input.size() * sizeof(int32_t), Indium::ResourceOptions::StorageModeShared);
	auto out = device->newBuffer(poison.data(), poison.size() * sizeof(int32_t), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(out, 0, 0);
	encoder->setBuffer(in, 0, 1);
	encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { input.size(), 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<int32_t> result(poison.size());
	std::memcpy(result.data(), out->contents(), result.size() * sizeof(int32_t));
	return result;
}

// Runs `kernel` and compares its results with `want`, `slots` per input value.
void check(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* kernel, const std::vector<int32_t>& input, const std::vector<int32_t>& want, const std::string& what) {
	try {
		size_t slots = want.size() / input.size();
		auto got = run(device, queue, library, kernel, input, slots);
		for (size_t i = 0; i < want.size(); ++i) {
			if (got[i] != want[i]) {
				std::printf("  %s: input 0x%08x slot %zu: got 0x%08x, expected 0x%08x\n", kernel, static_cast<uint32_t>(input[i / slots]), i % slots, static_cast<uint32_t>(got[i]), static_cast<uint32_t>(want[i]));
			}
		}
		report(got == want, std::string(kernel) + ": " + what);
	} catch (const std::exception& e) {
		report(false, std::string(kernel) + ": " + e.what());
	}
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
		auto library = device->newLibrary(float_to_bool_metallib, float_to_bool_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			// only inputs whose conversion LLVM defines: fptoui needs a result of at least 0 after truncation, and i1 holds at most 1 (fptosi, -1 at least)
			auto bits = [](float f) { int32_t b; std::memcpy(&b, &f, sizeof b); return b; };
			std::vector<float> unsignedInputs { 0.0f, 0.25f, 0.5f, 0.99f, 1.0f, 1.5f, 1.99f, -0.5f };
			std::vector<float> signedInputs { 0.0f, 0.5f, -0.5f, -0.99f, -1.0f, -1.5f };
			// the scalar, the same value as half, then the two lanes of the vector, all of the one input
			auto expected = [](const std::vector<float>& inputs) {
				std::vector<int32_t> want;
				for (auto f: inputs) {
					int32_t scalar = std::trunc(f) != 0;
					want.insert(want.end(), { scalar, scalar, scalar, scalar });
				}
				return want;
			};
			auto inputBits = [&](const std::vector<float>& inputs) {
				std::vector<int32_t> result;
				for (auto f: inputs) {
					result.push_back(bits(f));
				}
				return result;
			};
			check(device.get(), queue.get(), library.get(), "float_to_bool_unsigned", inputBits(unsignedInputs), expected(unsignedInputs), "fptoui of float, half and <2 x float> to i1 and <2 x i1>");
			check(device.get(), queue.get(), library.get(), "float_to_bool_signed", inputBits(signedInputs), expected(signedInputs), "fptosi of float, half and <2 x float> to i1 and <2 x i1>");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
