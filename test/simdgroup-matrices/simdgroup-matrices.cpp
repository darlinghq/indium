// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of simdgroup-matrices.metallib (see shadersrc/simdgroup-matrices.ll) in one threadgroup of 32
// threads and checks 8x8 simdgroup matrix loads, stores, the product with accumulation, filled and diagonal matrices,
// and air.get_simdgroup_size against what the Metal Shading Language specification defines. Prints SKIP and exits 0
// without a Vulkan device.

#include "simdgroup-matrices.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cmath>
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

constexpr uint32_t threads = 32;

// small integers and halves, exact in half precision too
float inputA(uint32_t i) {
	return float(int(i % 13) - 6) * 0.5f;
}

float inputH(uint32_t i) {
	return float(int(i % 7) - 3);
}

uint16_t toHalf(float value) {
	// the inputs and results are integers or halves of magnitude below 2048
	if (value == 0) {
		return std::signbit(value) ? 0x8000 : 0;
	}
	uint32_t bits;
	std::memcpy(&bits, &value, 4);
	uint32_t sign = (bits >> 16) & 0x8000;
	int exponent = int((bits >> 23) & 0xff) - 127 + 15;
	uint32_t mantissa = (bits >> 13) & 0x3ff;
	return uint16_t(sign | (uint32_t(exponent) << 10) | mantissa);
}

float fromHalf(uint16_t half) {
	uint32_t sign = uint32_t(half & 0x8000) << 16;
	uint32_t exponent = (half >> 10) & 0x1f;
	uint32_t mantissa = half & 0x3ff;
	if (exponent == 0 && mantissa == 0) {
		float zero;
		std::memcpy(&zero, &sign, 4);
		return zero;
	}
	uint32_t bits = sign | ((exponent - 15 + 127) << 23) | (mantissa << 13);
	float value;
	std::memcpy(&value, &bits, 4);
	return value;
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
		auto library = device->newLibrary(simdgroup_matrices_metallib, simdgroup_matrices_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("simdgroup_matrices"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<float> a(256);
				for (uint32_t i = 0; i < a.size(); ++i) {
					a[i] = inputA(i);
				}
				std::vector<uint16_t> h(128, 0xffff);
				for (uint32_t i = 0; i < 64; ++i) {
					h[i] = toHalf(inputH(i));
				}
				std::vector<float> unset(352 + 2 * threads, -1000.0f);
				auto aBuffer = device->newBuffer(a.data(), a.size() * 4, Indium::ResourceOptions::StorageModeShared);
				auto hBuffer = device->newBuffer(h.data(), h.size() * 2, Indium::ResourceOptions::StorageModeShared);
				auto outBuffer = device->newBuffer(unset.data(), unset.size() * 4, Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(aBuffer, 0, 0);
				encoder->setBuffer(hBuffer, 0, 1);
				encoder->setBuffer(outBuffer, 0, 2);
				encoder->setThreadgroupMemoryLength(64 * sizeof(float), 0);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<float> out(unset.size());
				std::memcpy(out.data(), outBuffer->contents(), out.size() * 4);
				std::vector<uint16_t> hOut(h.size());
				std::memcpy(hOut.data(), hBuffer->contents(), hOut.size() * 2);

				auto A = [&](uint32_t r, uint32_t c) { return a[r * 8 + c]; };
				// a[64..127] loaded transposed: element (r, c) is a[64 + c * 8 + r]
				auto Bt = [&](uint32_t r, uint32_t c) { return a[64 + c * 8 + r]; };
				bool product = true, transposedStore = true, origin = true, threadgroup = true, halves = true;
				for (uint32_t r = 0; r < 8; ++r) {
					for (uint32_t c = 0; c < 8; ++c) {
						float expected = r == c ? 1.0f : 0.0f;
						for (uint32_t k = 0; k < 8; ++k) {
							expected += A(r, k) * Bt(k, c);
						}
						product = product && out[r * 8 + c] == expected;
						transposedStore = transposedStore && out[64 + c * 8 + r] == A(r, c);
						origin = origin && out[128 + r * 8 + c] == a[(2 + r) * 16 + 1 + c];
						threadgroup = threadgroup && out[192 + r * 8 + c] == A(r, c);
						float rowSum = 0;
						for (uint32_t k = 0; k < 8; ++k) {
							rowSum += inputH(r * 8 + k);
						}
						halves = halves && fromHalf(hOut[64 + r * 8 + c]) == rowSum + inputH(r * 8 + c);
					}
				}
				report(product, "multiply_accumulate of a loaded, a transposed loaded and a diagonal matrix");
				report(transposedStore, "a transposed store");
				report(origin, "a load with a row length and an origin");
				report(threadgroup, "a store to and a load from threadgroup memory");
				report(halves, "half matrices: multiply_accumulate with a filled matrix");

				bool size = true, elements = true;
				for (uint32_t t = 0; t < threads; ++t) {
					float width = out[288 + t];
					size = size && width >= 1 && out[256 + t] == width;
					uint32_t lane = uint32_t(out[320 + t]);
					elements = elements && out[352 + 2 * t] == a[(2 * lane) & 63] && out[353 + 2 * t] == a[(2 * lane + 1) & 63];
				}
				std::printf("  simdgroup size %g\n", out[288]);
				report(size, "get_simdgroup_size is threads_per_simdgroup");
				report(elements, "thread_elements of lane l are elements 2l and 2l + 1");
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
