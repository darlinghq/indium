// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of simd-vectors.metallib (see shadersrc/simd-vectors.ll) in one threadgroup of four threads, one
// quad-group, and checks the simdgroup and quad-group functions of vectors and simd_is_first against what the Metal
// Shading Language specification defines. Prints SKIP and exits 0 without a Vulkan device.

#include "simd-vectors.h"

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

constexpr uint32_t threads = 4;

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
		auto library = device->newLibrary(simd_vectors_metallib, simd_vectors_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("simd_vectors"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<uint32_t> unset(threads * 16, 0xeeeeeeee);
				auto outBuffer = device->newBuffer(unset.data(), unset.size() * 4, Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(outBuffer, 0, 0);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<uint32_t> words(threads * 16);
				std::memcpy(words.data(), outBuffer->contents(), words.size() * 4);
				auto f = [&](uint32_t t, uint32_t k) {
					float value;
					std::memcpy(&value, &words[t * 16 + k], 4);
					return value;
				};
				bool shuffle = true, down = true, xorReduce = true, sum = true, half = true, first = true, max = true;
				for (uint32_t l = 0; l < threads; ++l) {
					uint32_t from = l < 3 ? l + 1 : l;
					shuffle = shuffle && f(l, 0) == 0.0f && f(l, 1) == 0.5f && f(l, 2) == 0.0f && f(l, 3) == 0.0f;
					down = down && f(l, 4) == float(from) && f(l, 5) == from + 0.5f && f(l, 6) == -float(from) && f(l, 7) == 2.0f * from;
					xorReduce = xorReduce && words[l * 16 + 8] == (1u ^ 2u ^ 3u ^ 4u) && words[l * 16 + 9] == (16u ^ 32u ^ 64u ^ 128u);
					sum = sum && f(l, 10) == 6.0f && f(l, 11) == 60.0f;
					half = half && f(l, 12) == float(l ^ 1) && f(l, 13) == -float(l ^ 1);
					first = first && words[l * 16 + 14] == (l == 0 ? 1u : 0u);
					max = max && words[l * 16 + 15] == 0;
					if (!(shuffle && down && xorReduce && sum && half && first && max)) {
						std::printf("  thread %u:", l);
						for (uint32_t k = 0; k < 16; ++k) {
							std::printf(" %08x", words[l * 16 + k]);
						}
						std::printf("\n");
					}
				}
				report(shuffle, "quad_shuffle of a float4");
				report(down, "quad_shuffle_down of a float4, the last lane keeping its own");
				report(xorReduce, "simd_xor of a uint2");
				report(sum, "simd_sum of a float2");
				report(half, "quad_shuffle_xor of a half2");
				report(first, "simd_is_first is true for the first lane only");
				report(max, "simd_max of an int2");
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
