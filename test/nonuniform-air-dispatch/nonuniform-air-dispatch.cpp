// Copyright (C) 2026 Lubos Dolezel
//
// dispatchThreads over a grid that is not a multiple of the threadgroup size, for kernels that come as AIR
// (the output of Metal's compiler) and not as MSL translated by mslc: the documented contract is that exactly the
// threads of the grid run, in one, two and three dimensions. A kernel with a threadgroup barrier cannot let its
// threads leave early, so a dispatch that cuts a threadgroup is refused for it. Prints SKIP and exits 0 without
// a Vulkan device.

#include "nonuniform-air-dispatch.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

constexpr uint32_t poison = 0xDEADBEEF;
constexpr size_t slots = 64;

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
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(100000000);
			}
		});
		auto queue = device->newCommandQueue();
		auto library = device->newLibrary(nonuniform_air_dispatch_metallib, nonuniform_air_dispatch_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			// the buffer has room for `slots` words, and the words past those the grid covers must stay untouched
			auto out = device->newBuffer(slots * sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);
			auto words = static_cast<uint32_t*>(out->contents());

			// Runs the kernel; returns whether the dispatch was accepted. `written` is the number of slots that hold the
			// value `expected` gives for them, or -1 if one holds anything else than that or the poison.
			auto run = [&](const char* name, Indium::Size grid, Indium::Size threadgroup, bool threads,
				const std::function<uint32_t(size_t)>& expected, size_t& written) {
				for (size_t i = 0; i < slots; ++i) {
					words[i] = poison;
				}
				auto pso = device->newComputePipelineState(library->newFunction(name));
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pso);
				encoder->setBuffer(out, 0, 0);
				bool ok = true;
				try {
					if (threads) {
						encoder->dispatchThreads(grid, threadgroup);
					} else {
						encoder->dispatchThreadgroups(grid, threadgroup);
					}
				} catch (const std::runtime_error&) {
					ok = false;
				}
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				written = 0;
				for (size_t i = 0; i < slots; ++i) {
					if (words[i] == poison) {
						continue;
					}
					if (words[i] != expected(i)) {
						written = size_t(-1);
						return ok;
					}
					++written;
				}
				return ok;
			};
			auto sequence = [](size_t i) { return uint32_t(i + 1); };
			auto branch = [](size_t i) { return uint32_t(i % 2 ? i + 101 : i + 1); };

			size_t written = 0;
			bool ok = run("mark1D", { 10, 1, 1 }, { 4, 1, 1 }, true, sequence, written);
			report(ok && written == 10, "dispatchThreads of 10 threads in threadgroups of 4 runs exactly 10 threads");

			ok = run("mark1D", { 1, 1, 1 }, { 4, 1, 1 }, true, sequence, written);
			report(ok && written == 1, "dispatchThreads of one thread in a threadgroup of 4 runs one thread");

			ok = run("mark1D", { 12, 1, 1 }, { 4, 1, 1 }, true, sequence, written);
			report(ok && written == 12, "dispatchThreads of a whole number of threadgroups still runs every thread");

			ok = run("mark1D", { 3, 1, 1 }, { 4, 1, 1 }, false, sequence, written);
			report(ok && written == 12, "dispatchThreadgroups runs every thread of every threadgroup");

			ok = run("mark2D", { 5, 3, 1 }, { 2, 2, 1 }, true, [](size_t i) { return uint32_t(1 + (i / 5) * 10 + i % 5); }, written);
			report(ok && written == 15, "dispatchThreads of 5 x 3 threads in threadgroups of 2 x 2 runs exactly 15 threads");

			ok = run("mark3D", { 5, 3, 2 }, { 2, 2, 2 }, true,
				[](size_t i) { return uint32_t(1 + (i / 15) * 100 + ((i / 5) % 3) * 10 + i % 5); }, written);
			report(ok && written == 30, "dispatchThreads of 5 x 3 x 2 threads in threadgroups of 2 x 2 x 2 runs exactly 30 threads");

			ok = run("mark_branch", { 11, 1, 1 }, { 4, 1, 1 }, true, branch, written);
			report(ok && written == 11, "a kernel with a branch runs exactly the threads of a cut grid");

			// [[threads_per_grid]] is the grid that was dispatched, not the whole threadgroups that cover it
			ok = run("mark_grid_size", { 10, 1, 1 }, { 4, 1, 1 }, true, [](size_t) { return uint32_t(10); }, written);
			report(ok && written == 10, "threads_per_grid of a cut grid is the size of the grid");
			ok = run("mark_grid_size", { 12, 1, 1 }, { 4, 1, 1 }, true, [](size_t) { return uint32_t(12); }, written);
			report(ok && written == 12, "threads_per_grid of a grid of whole threadgroups is the size of the grid");
			ok = run("mark_grid_size", { 3, 1, 1 }, { 4, 1, 1 }, false, [](size_t) { return uint32_t(12); }, written);
			report(ok && written == 12, "threads_per_grid of dispatchThreadgroups is the threads of its threadgroups");

			// a kernel that cannot skip threads
			ok = run("mark_barrier", { 8, 1, 1 }, { 4, 1, 1 }, true, sequence, written);
			report(ok && written == 8, "a kernel with a barrier runs a grid that is a whole number of threadgroups");
			ok = run("mark_barrier", { 10, 1, 1 }, { 4, 1, 1 }, true, sequence, written);
			report(!ok && written == 0, "a kernel with a barrier is refused for a grid that is cut and runs nothing");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	return failures ? 1 : 0;
}
