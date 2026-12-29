// Copyright (C) 2026 Lubos Dolezel

#include "quad-arith.h"

#include <indium/indium.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

constexpr size_t threadCount = 64;
unsigned failures;

template<typename T, size_t N>
struct Cell {
	T component[N];
};

template<typename T>
bool equal(T a, T b) {
	if constexpr (std::is_floating_point_v<T>) {
		return std::fabs(a - b) < 0.0001f;
	}
	return a == b;
}

template<typename T, size_t N>
void check(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library,
	const char* kernel, size_t slots) {
	static_assert(sizeof(Cell<T, N>) == sizeof(T) * N);
	std::vector<Cell<T, N>> input(threadCount);
	for (size_t t = 0; t < threadCount; ++t) {
		for (size_t c = 0; c < N; ++c) {
			auto i = (t % 4 + c + (t / 4) % 2) % 4;
			if constexpr (std::is_integral_v<T> && sizeof(T) < 4) {
				const T values[] { T(19), T(-37), std::numeric_limits<T>::max(), T(12) };
				input[t].component[c] = values[i];
			} else {
				input[t].component[c] = static_cast<T>(1 + i);
			}
		}
	}
	std::vector<Cell<T, N>> poison(threadCount * slots);
	std::memset(poison.data(), 0xa5, poison.size() * sizeof(poison[0]));
	auto in = device->newBuffer(input.data(), input.size() * sizeof(input[0]), Indium::ResourceOptions::StorageModeShared);
	auto out = device->newBuffer(poison.data(), poison.size() * sizeof(poison[0]), Indium::ResourceOptions::StorageModeShared);
	auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(out, 0, 0);
	encoder->setBuffer(in, 0, 1);
	encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threadCount, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<Cell<T, N>> got(poison.size());
	std::memcpy(got.data(), out->contents(), got.size() * sizeof(got[0]));

	bool ok = true;
	for (size_t t = 0; t < threadCount && ok; ++t) {
		const size_t base = t & ~size_t(3);
		const size_t lane = t & 3;
		for (size_t c = 0; c < N && ok; ++c) {
			T sum = 0;
			T product = 1;
			T minimum = input[base].component[c];
			T maximum = minimum;
			T bitAnd = input[base].component[c];
			T bitOr = 0;
			T bitXor = 0;
			for (size_t i = 0; i < 4; ++i) {
				const T value = input[base + i].component[c];
				sum = static_cast<T>(sum + value);
				product = static_cast<T>(product * value);
				minimum = std::min(minimum, value);
				maximum = std::max(maximum, value);
				if constexpr (std::is_integral_v<T>) {
					bitAnd = static_cast<T>(bitAnd & value);
					bitOr = static_cast<T>(bitOr | value);
					bitXor = static_cast<T>(bitXor ^ value);
				}
			}
			T exclusiveSum = 0;
			T exclusiveProduct = 1;
			for (size_t i = 0; i < lane; ++i) {
				exclusiveSum = static_cast<T>(exclusiveSum + input[base + i].component[c]);
				exclusiveProduct = static_cast<T>(exclusiveProduct * input[base + i].component[c]);
			}
			std::vector<T> wanted { sum, product, maximum, minimum, exclusiveSum,
				static_cast<T>(exclusiveSum + input[t].component[c]), exclusiveProduct,
				static_cast<T>(exclusiveProduct * input[t].component[c]) };
			if constexpr (std::is_integral_v<T>) {
				wanted.push_back(bitAnd);
				wanted.push_back(bitOr);
				wanted.push_back(bitXor);
			}
			wanted.push_back(input[base + 2].component[c]);
			wanted.push_back(input[base].component[c]);
			wanted.push_back(input[base + ((lane + 3) & 3)].component[c]);
			wanted.push_back(input[base + ((lane + 1) & 3)].component[c]);
			for (size_t slot = 0; slot < wanted.size(); ++slot) {
				if (!equal(got[t * slots + slot].component[c], wanted[slot])) {
					std::printf("  %s thread %zu component %zu slot %zu differs\n", kernel, t, c, slot);
					ok = false;
					break;
				}
			}
		}
	}
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", kernel);
	failures += !ok;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	if (Indium::copyAllDevices().empty()) {
		std::puts("SKIP no device");
		Indium::finit();
		return 0;
	}
	auto device = Indium::createSystemDefaultDevice();
	std::atomic<bool> polling { true };
	std::thread pollingThread([&]() {
		while (polling) device->pollEvents(100000000);
	});
	auto queue = device->newCommandQueue();
	auto library = device->newLibrary(quad_arith_metallib, quad_arith_metallib_len);
	check<int8_t, 1>(device.get(), queue.get(), library.get(), "q_char", 17);
	check<int8_t, 4>(device.get(), queue.get(), library.get(), "q_char4", 17);
	check<int16_t, 1>(device.get(), queue.get(), library.get(), "q_short", 17);
	check<int16_t, 4>(device.get(), queue.get(), library.get(), "q_short4", 17);
	check<int32_t, 1>(device.get(), queue.get(), library.get(), "q_int", 17);
	check<int32_t, 4>(device.get(), queue.get(), library.get(), "q_int4", 17);
	check<uint32_t, 1>(device.get(), queue.get(), library.get(), "q_uint", 17);
	check<uint32_t, 4>(device.get(), queue.get(), library.get(), "q_uint4", 17);
	check<float, 1>(device.get(), queue.get(), library.get(), "q_float", 14);
	check<float, 4>(device.get(), queue.get(), library.get(), "q_float4", 14);
	check<_Float16, 1>(device.get(), queue.get(), library.get(), "q_half", 14);
	check<_Float16, 4>(device.get(), queue.get(), library.get(), "q_half4", 14);
	polling = false;
	device->wakeupEventLoop();
	pollingThread.join();
	Indium::finit();
	return failures ? 1 : 0;
}
