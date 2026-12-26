// Copyright (C) 2026 Lubos Dolezel
//
// Dispatches with the same threadgroup size reuse one Vulkan pipeline: a compute pipeline state makes a pipeline for
// each distinct set of dispatch parameters and keeps it for the next dispatch, instead of making one per dispatch.
// Checks that many dispatches in one encoder, and in later command buffers, leave one pipeline per threadgroup size,
// that the number kept stays bounded when many sizes are used, that a pipeline let go while an encoder still uses it
// stays valid until the commands have run, and that every dispatch still computes the right result.
//
// Pipeline states made from the same code, also by way of different libraries, share their Vulkan pipelines, which are
// destroyed with the last state that uses them.

#include "add.h"

#include <indium/indium.hpp>
#include <indium/compute-pipeline.private.hpp>
#include <indium/device.private.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

static constexpr size_t arrayLength = 4096;

int main() {
	Indium::init(nullptr, 0, !!getenv("INDIUM_TEST_VALIDATION"));
	int failures = 0;
	{
		auto device = Indium::createSystemDefaultDevice();
		std::atomic<bool> polling { true };
		std::thread poller([&]() {
			while (polling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto library = device->newLibrary(compute_add, compute_add_len);
		auto pso = device->newComputePipelineState(library->newFunction("add_arrays"));
		auto privatePSO = std::dynamic_pointer_cast<Indium::PrivateComputePipelineState>(pso);
		auto queue = device->newCommandQueue();

		auto a = device->newBuffer(arrayLength * sizeof(float), Indium::ResourceOptions::StorageModeShared);
		auto b = device->newBuffer(arrayLength * sizeof(float), Indium::ResourceOptions::StorageModeShared);
		auto result = device->newBuffer(arrayLength * sizeof(float), Indium::ResourceOptions::StorageModeShared);
		auto fa = static_cast<float*>(a->contents());
		auto fb = static_cast<float*>(b->contents());
		auto fr = static_cast<float*>(result->contents());
		for (size_t i = 0; i < arrayLength; ++i) {
			fa[i] = static_cast<float>(i);
			fb[i] = static_cast<float>(i) * 0.5f;
		}

		auto check = [&](const char* what, size_t kept) {
			bool ok = true;
			for (size_t i = 0; i < arrayLength; ++i) {
				if (fr[i] != fa[i] + fb[i]) {
					std::printf("FAIL: %s: element %zu is %f, not %f\n", what, i, fr[i], fa[i] + fb[i]);
					ok = false;
					break;
				}
			}
			auto count = privatePSO->keptPipelineCount();
			if (count != kept) {
				std::printf("FAIL: %s: %zu pipelines kept, expected %zu\n", what, count, kept);
				ok = false;
			}
			if (ok) {
				std::printf("PASS: %s\n", what);
			} else {
				++failures;
			}
		};

		// a run of dispatches, each over a slice of the arrays, in one encoder: one pipeline
		auto encodeSlices = [&](Indium::ComputeCommandEncoder& encoder, size_t threads) {
			for (size_t offset = 0; offset < arrayLength; offset += 64) {
				encoder.setBuffer(a, offset * sizeof(float), 0);
				encoder.setBuffer(b, offset * sizeof(float), 1);
				encoder.setBuffer(result, offset * sizeof(float), 2);
				encoder.dispatchThreadgroups(Indium::Size { 64 / threads, 1, 1 }, Indium::Size { threads, 1, 1 });
			}
		};

		{
			std::fill(fr, fr + arrayLength, -1.0f);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(pso);
			encodeSlices(*encoder, 32);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			check("64 dispatches of one threadgroup size in one encoder", 1);
		}

		{
			// later command buffers with the same size and one more size
			for (size_t threads: { 32, 16, 32 }) {
				std::fill(fr, fr + arrayLength, -1.0f);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pso);
				encodeSlices(*encoder, threads);
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
			}
			check("three more command buffers with two threadgroup sizes", 2);
		}

		{
			// more distinct sizes than are kept, all in one encoder: the ones let go stay alive with the encoder
			std::fill(fr, fr + arrayLength, -1.0f);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(pso);
			size_t sizes = Indium::PrivateComputePipelineState::maxKeptPipelines + 8;
			size_t chunk = arrayLength / sizes;
			for (size_t i = 0; i < sizes; ++i) {
				size_t threads = i + 1;
				size_t offset = i * chunk;
				encoder->setBuffer(a, offset * sizeof(float), 0);
				encoder->setBuffer(b, offset * sizeof(float), 1);
				encoder->setBuffer(result, offset * sizeof(float), 2);
				// whole threadgroups only, so the kernel needs no grid size
				encoder->dispatchThreadgroups(Indium::Size { chunk / threads, 1, 1 }, Indium::Size { threads, 1, 1 });
				// what the whole threadgroups left out is added on the CPU, so that every element is checked
				for (size_t e = offset + (chunk / threads) * threads; e < offset + chunk; ++e) {
					fr[e] = fa[e] + fb[e];
				}
			}
			for (size_t e = sizes * chunk; e < arrayLength; ++e) {
				fr[e] = fa[e] + fb[e];
			}
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			check("more threadgroup sizes than are kept", Indium::PrivateComputePipelineState::maxKeptPipelines);
		}

		{
			auto& shared = std::dynamic_pointer_cast<Indium::PrivateDevice>(device)->sharedComputePipelines();
			auto newState = [&]() {
				auto state = device->newComputePipelineState(device->newLibrary(compute_add, compute_add_len)->newFunction("add_arrays"));
				return std::dynamic_pointer_cast<Indium::PrivateComputePipelineState>(state);
			};
			auto expect = [&](const char* what, bool ok) {
				std::printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
				failures += ok ? 0 : 1;
			};
			// no other pipeline has this size
			const Indium::Size size { 48, 1, 1 };
			auto before = shared.count();
			auto first = newState();
			auto second = newState();
			auto firstPipeline = first->createPipeline(size, {});
			expect("a pipeline that no other state has is new", shared.count() == before + 1);
			auto secondPipeline = second->createPipeline(size, {});
			expect("states made from the same code share it", firstPipeline->pipeline == secondPipeline->pipeline && shared.count() == before + 1);
			auto other = second->createPipeline(Indium::Size { 56, 1, 1 }, {});
			expect("another threadgroup size has its own", other->pipeline != secondPipeline->pipeline && shared.count() == before + 2);

			// the state and the library that the shared pipeline was made with are gone, and it still works
			firstPipeline = nullptr;
			secondPipeline = nullptr;
			first = nullptr;
			std::fill(fr, fr + arrayLength, -1.0f);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(second);
			encoder->setBuffer(a, 0, 0);
			encoder->setBuffer(b, 0, 1);
			encoder->setBuffer(result, 0, 2);
			encoder->dispatchThreadgroups(Indium::Size { 2, 1, 1 }, size);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			bool right = shared.count() == before + 2;
			for (size_t i = 0; i < 2 * size.width; ++i) {
				right = right && fr[i] == fa[i] + fb[i];
			}
			expect("it outlives the state it was made for", right);

			encoder = nullptr;
			commandBuffer = nullptr;
			other = nullptr;
			second = nullptr;
			expect("it is destroyed with its last user", shared.count() == before);
		}

		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures == 0 ? 0 : 1;
}
