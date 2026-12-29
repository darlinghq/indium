// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <indium/indium.hpp>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <utility>

namespace AirTest {

class Device {
	std::atomic<bool> polling { true };
	std::thread poller;
	bool ownsIndium;

public:
	std::shared_ptr<Indium::Device> device;
	std::shared_ptr<Indium::CommandQueue> queue;

	explicit Device(std::shared_ptr<Indium::Device> existing = {}): ownsIndium(!existing), device(std::move(existing)) {
		if (ownsIndium) {
			Indium::init(nullptr, 0, false);
			device = Indium::createSystemDefaultDevice();
		}
		if (device) {
			queue = device->newCommandQueue();
			poller = std::thread([this] {
				while (polling) device->pollEvents(UINT64_MAX);
			});
		}
	}

	~Device() {
		if (poller.joinable()) {
			polling = false;
			device->wakeupEventLoop();
			poller.join();
		}
		queue.reset();
		device.reset();
		if (ownsIndium) Indium::finit();
	}

	std::shared_ptr<Indium::Library> library(const void* bytes, size_t length) {
		std::string error;
		auto library = device->newLibrary(bytes, length, &error);
		if (!library) throw std::runtime_error(error);
		return library;
	}

	void complete(const std::shared_ptr<Indium::CommandBuffer>& command) {
		command->commit();
		command->waitUntilCompleted();

	}

	std::shared_ptr<Indium::Buffer> dispatch(const std::shared_ptr<Indium::Library>& library, const char* kernel,
		const void* input, size_t inputSize, size_t resultSize, size_t count, size_t groupWidth) {
		auto in = device->newBuffer(input, inputSize, Indium::ResourceOptions::StorageModeShared);
		auto out = device->newBuffer(resultSize, Indium::ResourceOptions::StorageModeShared);
		std::memset(out->contents(), 0xa5, resultSize);
		auto state = device->newComputePipelineState(library->newFunction(kernel));
		auto command = queue->commandBuffer();
		auto encoder = command->computeCommandEncoder();
		encoder->setComputePipelineState(state);
		encoder->setBuffer(out, 0, 0);
		encoder->setBuffer(in, 0, 1);
		encoder->dispatchThreads({ count, 1, 1 }, { groupWidth, 1, 1 });
		encoder->endEncoding();
		complete(command);
		return out;
	}
};

template<typename Test>
int run(Test test) {
	try {
		Device gpu;
		if (!gpu.device) {
			std::puts("SKIP no Vulkan device");
			return 77;
		}
		test(gpu);
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "FAIL %s\n", error.what());
		return 1;
	}
}

}
