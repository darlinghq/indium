// Copyright (C) 2026 Lubos Dolezel
//
// Dispatches with the same threadgroup size reuse one Vulkan pipeline: a compute pipeline state makes a pipeline for
// each distinct set of dispatch parameters and keeps it for the next dispatch, instead of making one per dispatch.
// Checks that many dispatches in one encoder, and in later command buffers, leave one pipeline per threadgroup size,
// that the number kept stays bounded when many sizes are used, that a pipeline let go while an encoder still uses it
// stays valid until the commands have run, and that every dispatch still computes the right result.

#include "add.h"

#include <indium/indium.hpp>
#include <indium/compute-pipeline.private.hpp>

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

		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures == 0 ? 0 : 1;
}
