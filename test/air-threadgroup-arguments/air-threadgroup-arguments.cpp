// SPDX-FileCopyrightText: 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0
//
// Runs the kernels of air-threadgroup-arguments.metallib, whose threadgroup memory arguments have the indices of buffers
// (see README.md). Prints SKIP and exits 0 without a Vulkan device.

#include "air-threadgroup-arguments.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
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
		std::atomic<bool> keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		auto library = device->newLibrary(air_threadgroup_arguments_metallib, air_threadgroup_arguments_metallib_len);
		report(library != nullptr, "the library loads");

		auto newBuffer = [&](size_t length) {
			return device->newBuffer(length, Indium::ResourceOptions::StorageModeShared);
		};
		auto words = [](const std::shared_ptr<Indium::Buffer>& buffer) { return static_cast<uint32_t*>(buffer->contents()); };
		auto floats = [](const std::shared_ptr<Indium::Buffer>& buffer) { return static_cast<float*>(buffer->contents()); };
		// one dispatch of a kernel, whose bindings `encode` makes; false when there is no such kernel
		auto run = [&](const char* name, const std::function<void(const std::shared_ptr<Indium::ComputeCommandEncoder>&)>& encode) {
			auto function = library ? library->newFunction(name) : nullptr;
			if (!function) {
				std::printf("     no function %s\n", name);
				return false;
			}
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(device->newComputePipelineState(function));
			encode(encoder);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			return true;
		};

		{
			constexpr size_t groups = 3, n = 64, m = 16;
			auto first = newBuffer(groups * n * sizeof(float)), second = newBuffer(m * sizeof(float));
			for (size_t i = 0; i < groups * n; ++i) {
				floats(first)[i] = float(i);
			}
			for (size_t i = 0; i < m; ++i) {
				floats(second)[i] = float(i);
			}
			bool ok = run("reverse", [&](const auto& encoder) {
				encoder->setBuffer(first, 0, 0);
				encoder->setThreadgroupMemoryLength(n * sizeof(float), 0);
				encoder->dispatchThreadgroups({ groups, 1, 1 }, { n, 1, 1 });
				encoder->setBuffer(second, 0, 0);
				encoder->setThreadgroupMemoryLength(m * sizeof(float), 0);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { m, 1, 1 });
			});
			for (size_t i = 0; i < groups * n; ++i) {
				ok = ok && floats(first)[i] == float(i / n * n + (n - 1 - i % n));
			}
			report(ok, "reverse: each threadgroup has memory of its own, not the buffer with the same index");
			ok = true;
			for (size_t i = 0; i < m; ++i) {
				ok = ok && floats(second)[i] == float(m - 1 - i);
			}
			report(ok, "reverse: another length for a second dispatch");
		}

		{
			constexpr size_t n = 32;
			auto out = newBuffer(n * sizeof(uint32_t));
			bool ok = run("pair", [&](const auto& encoder) {
				encoder->setBuffer(out, 0, 0);
				encoder->setThreadgroupMemoryLength(n * 4, 0);
				encoder->setThreadgroupMemoryLength(n * 16, 1);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { n, 1, 1 });
			});
			for (size_t i = 0; i < n; ++i) {
				ok = ok && words(out)[i] == 11 * (n - 1 - i);
			}
			report(ok, "pair: two arguments, each sized by its own index and element size");
		}

		{
			constexpr size_t n = 64, count = 50, scale = 2;
			auto parameters = newBuffer(256), in = newBuffer(count * sizeof(float)), out = newBuffer(6 * sizeof(float));
			words(parameters)[0] = count;
			words(parameters)[1] = scale;
			for (size_t i = 0; i < count; ++i) {
				floats(in)[i] = float(i);
			}
			bool ok = run("reduce", [&](const auto& encoder) {
				encoder->setBuffer(parameters, 0, 0);
				encoder->setBuffer(in, 0, 1);
				encoder->setBuffer(out, 0, 2);
				encoder->setThreadgroupMemoryLength(n * 32, 0);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { n, 1, 1 });
			});
			const float total = float(scale * count * (count - 1) / 2);
			const float expected[] = { total, 0, float(n), total, 2 * total, 3 * total };
			report(ok && std::memcmp(out->contents(), expected, sizeof(expected)) == 0, "reduce: a reduction over structures");
			bool untouched = words(parameters)[0] == count && words(parameters)[1] == scale;
			for (size_t i = 2; i < 64; ++i) {
				untouched = untouched && words(parameters)[i] == 0;
			}
			report(untouched, "reduce: the buffer with the index of the threadgroup memory is not written");
		}

		{
			constexpr size_t n = 64;
			auto out = newBuffer(n);
			bool ok = run("bytes", [&](const auto& encoder) {
				encoder->setBuffer(out, 0, 0);
				encoder->setThreadgroupMemoryLength(n, 0);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { n, 1, 1 });
			});
			for (size_t i = 0; i < n; ++i) {
				ok = ok && static_cast<uint8_t*>(out->contents())[i] == uint8_t(i * 7 + 1);
			}
			report(ok, "bytes: bytes stored by different threads and read as words");
		}

		{
			constexpr size_t n = 64;
			auto out = newBuffer(n * sizeof(float));
			bool ok = run("components", [&](const auto& encoder) {
				encoder->setBuffer(out, 0, 0);
				encoder->setThreadgroupMemoryLength(n * sizeof(float), 0);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { n, 1, 1 });
			});
			for (size_t i = 0; i < n; ++i) {
				ok = ok && floats(out)[i] == float(n - 1 - i);
			}
			report(ok, "components: vectors read as one array of their components");
		}

		{
			constexpr size_t n = 64;
			auto out = newBuffer(2 * sizeof(uint32_t));
			bool ok = run("count", [&](const auto& encoder) {
				encoder->setBuffer(out, 0, 0);
				encoder->setThreadgroupMemoryLength(16, 3);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { n, 1, 1 });
			});
			report(ok && words(out)[0] == n && words(out)[1] == n - 1, "count: atomic functions");
		}

		{
			constexpr size_t n = 32;
			auto out = newBuffer(n * sizeof(uint32_t));
			bool ok = true;
			for (uint32_t which = 0; which < 2; ++which) {
				ok = run("choose", [&](const auto& encoder) {
					encoder->setBuffer(out, 0, 0);
					encoder->setBytes(&which, sizeof(which), 1);
					encoder->setThreadgroupMemoryLength(n * 4, 0);
					encoder->setThreadgroupMemoryLength(n * 4, 1);
					encoder->dispatchThreadgroups({ 1, 1, 1 }, { n, 1, 1 });
				}) && ok;
				for (uint32_t i = 0; i < n; ++i) {
					ok = ok && words(out)[i] == i * (i + 1) / 2 + which * 100 * (i + 1);
				}
			}
			report(ok, "choose: one of two arguments, chosen at run time");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	return failures ? 1 : 0;
}
