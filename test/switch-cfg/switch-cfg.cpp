// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernels in switch-cfg.metallib, whose control flow branches with LLVM switch instructions (cases that
// meet in a phi, fall into each other, share a block, return on their own, a switch nested in a branch or in a
// loop, an unreachable default), and compares what each thread writes with the value the switch selects.
// Prints SKIP and exits 0 without a Vulkan device.

#include "switch-cfg.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t threadCount = 16;

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

// Runs `kernel` with one thread per element of in[] = { 1000 * id } and returns out[].
std::vector<int32_t> run(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* kernel) {
	auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
	if (!pipeline) {
		throw std::runtime_error(std::string(kernel) + " did not load");
	}
	std::vector<int32_t> input(threadCount);
	for (size_t i = 0; i < threadCount; ++i) {
		input[i] = static_cast<int32_t>(1000 * i);
	}
	std::vector<int32_t> poison(threadCount);
	std::memset(poison.data(), 0xA5, poison.size() * sizeof(int32_t));
	auto in = device->newBuffer(input.data(), input.size() * sizeof(int32_t), Indium::ResourceOptions::StorageModeShared);
	auto out = device->newBuffer(poison.data(), poison.size() * sizeof(int32_t), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(out, 0, 0);
	encoder->setBuffer(in, 0, 1);
	encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threadCount, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<int32_t> result(threadCount);
	std::memcpy(result.data(), out->contents(), result.size() * sizeof(int32_t));
	return result;
}

// Runs `kernel` and compares out[id] with want(id) for every thread.
void check(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* kernel, const std::function<int32_t(uint32_t)>& want, const std::string& what) {
	try {
		auto got = run(device, queue, library, kernel);
		bool ok = true;
		for (uint32_t id = 0; id < threadCount; ++id) {
			if (got[id] != want(id)) {
				std::printf("  %s: thread %u: got %d, expected %d\n", kernel, id, got[id], want(id));
				ok = false;
			}
		}
		report(ok, std::string(kernel) + ": " + what);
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
		auto library = device->newLibrary(switch_cfg_metallib, switch_cfg_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			auto tens = [](uint32_t id) { return static_cast<int32_t>(10 * ((id & 3) + 1)); };
			check(device.get(), queue.get(), library.get(), "switch_phi", tens, "cases meet in a phi");
			check(device.get(), queue.get(), library.get(), "switch_fallthrough", [](uint32_t id) {
				return (id & 3) == 0 ? 3 : (id & 3) == 1 ? 2 : 0;
			}, "a case falls into the next case's block");
			check(device.get(), queue.get(), library.get(), "switch_shared", [](uint32_t id) {
				int32_t x = static_cast<int32_t>(1000 * id);
				return (id & 1) ? x + 1 : (id & 3) == 2 ? x + 2 : 0;
			}, "cases share a block and the default is the merge block");
			check(device.get(), queue.get(), library.get(), "switch_nested", [](uint32_t id) {
				static const int32_t values[] = { 5, 6, 6, 8 };
				return id < 8 ? values[id & 3] : -1;
			}, "a switch in one arm of a branch");
			check(device.get(), queue.get(), library.get(), "switch_loop", [](uint32_t) { return 1111; }, "a switch in a loop body");
			check(device.get(), queue.get(), library.get(), "switch_returns", tens, "every case returns on its own");
			check(device.get(), queue.get(), library.get(), "switch_unreachable_default", tens, "the default is unreachable");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
