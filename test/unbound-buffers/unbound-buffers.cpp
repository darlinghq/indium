// Copyright (C) 2026 Lubos Dolezel
//
// Runs a kernel that reads a buffer argument while no buffer at all is bound for the dispatch (only its output
// texture is). Metal leaves the result of such a read undefined, but it must not fault: the read has to go
// through the device's zero-filled fallback buffer and give 0. A second dispatch binds the buffer and checks that
// the kernel then reads the value from it.
// Prints SKIP and exits 0 without a Vulkan device.

#include "unbound-buffers.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

// Dispatches the kernel once, with `values` bound at buffer index 0 unless it is null, and returns the texel it wrote.
void runOnce(Indium::Device* device, Indium::CommandQueue* queue, std::shared_ptr<Indium::ComputePipelineState> pipeline, std::shared_ptr<Indium::Buffer> values, float texel[4]) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = Indium::TextureType::e2D;
	descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
	descriptor.width = 1;
	descriptor.height = 1;
	descriptor.depth = 1;
	descriptor.arrayLength = 1;
	descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
	auto texture = device->newTexture(descriptor);
	if (!texture) {
		throw std::runtime_error("the output texture was not created");
	}

	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setTexture(texture, 0);
	if (values) {
		encoder->setBuffer(values, 0, 0);
	}
	encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();

	std::memset(texel, 0xEE, 4 * sizeof(float));
	texture->getBytes(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { 1, 1, 1 } }, 0, 0, texel, 4 * sizeof(float), 4 * sizeof(float));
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
		auto library = device->newLibrary(unbound_buffers_metallib, unbound_buffers_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("read_unbound_buffer"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}

				float texel[4];
				runOnce(device.get(), queue.get(), pipeline, nullptr, texel);
				std::printf("  unbound: %g %g %g %g\n", texel[0], texel[1], texel[2], texel[3]);
				report(texel[1] == 0.25f && texel[2] == 0.5f && texel[3] == 1.0f, "the kernel runs with no buffer bound");
				report(texel[0] == 0.0f, "a buffer that is not bound reads as zero");

				uint32_t contents[4] = { 1, 2, 7, 3 };
				auto values = device->newBuffer(contents, sizeof(contents), Indium::ResourceOptions::StorageModeShared);
				runOnce(device.get(), queue.get(), pipeline, values, texel);
				std::printf("  bound: %g %g %g %g\n", texel[0], texel[1], texel[2], texel[3]);
				report(texel[0] == 7.0f && texel[1] == 0.25f, "a bound buffer is read");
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
