// Copyright (C) 2026 Lubos Dolezel

#include "quad-votes.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

int main() {
	constexpr size_t threads = 64;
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
	auto library = device->newLibrary(quad_votes_metallib, quad_votes_metallib_len);
	auto pipeline = device->newComputePipelineState(library->newFunction("votes"));
	std::vector<int32_t> input(threads);
	for (size_t t = 0; t < threads; ++t) {
		static constexpr int32_t evenQuad[] { 1, -3, 4, 5 };
		static constexpr int32_t oddQuad[] { -2, -3, 4, -5 };
		input[t] = ((t / 4) & 1 ? oddQuad : evenQuad)[t & 3];
	}
	std::vector<uint32_t> poison(threads * 8, 0xa5a5a5a5u);
	auto in = device->newBuffer(input.data(), input.size() * sizeof(input[0]), Indium::ResourceOptions::StorageModeShared);
	auto out = device->newBuffer(poison.data(), poison.size() * sizeof(poison[0]), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(out, 0, 0);
	encoder->setBuffer(in, 0, 1);
	encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<uint32_t> got(poison.size());
	std::memcpy(got.data(), out->contents(), got.size() * sizeof(got[0]));
	bool ok = true;
	for (size_t t = 0; t < threads && ok; ++t) {
		const size_t base = t & ~size_t(3);
		const size_t lane = t & 3;
		uint32_t ballot = 0;
		uint32_t branch = 0;
		for (size_t i = 0; i < 4; ++i) {
			ballot |= input[base + i] > 0 ? 1u << i : 0;
			branch |= (input[base + i] & 1) ? 1u << i : 0;
		}
		unsigned first = 0;
		while (!(branch & (1u << first))) ++first;
		const uint32_t wanted[] {
			static_cast<uint32_t>(t / 4), static_cast<uint32_t>(lane), ballot == 15, ballot != 0,
			lane == 0, 15, ballot,
			(input[t] & 1) ? branch | (lane == first ? 256u : 0u) | (first << 16) : 77u,
		};
		for (size_t slot = 0; slot < 8; ++slot) {
			if (got[t * 8 + slot] != wanted[slot]) {
				std::printf("FAIL votes thread %zu slot %zu: got %u expected %u\n",
					t, slot, got[t * 8 + slot], wanted[slot]);
				ok = false;
				break;
			}
		}
	}
	std::printf("%s votes with divergent quad branches\n", ok ? "PASS" : "FAIL");
	polling = false;
	device->wakeupEventLoop();
	pollingThread.join();
	Indium::finit();
	return ok ? 0 : 1;
}
