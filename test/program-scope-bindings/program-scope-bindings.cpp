// Copyright (C) 2026 Lubos Dolezel
//
// Runs a kernel whose resources are bound at program scope (MSL 3.2) rather than passed as arguments: a buffer,
// a second global on the same buffer index, a texture read by coordinate, a sampled texture and a sampler. Each is
// bound at its index like an argument would be, and the kernel writes what it read to its output texture.
// Prints SKIP and exits 0 without a Vulkan device.

#include "program-scope-bindings.h"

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

std::shared_ptr<Indium::Texture> newTexel(Indium::Device* device, Indium::TextureUsage usage, const float* texel) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = Indium::TextureType::e2D;
	descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
	descriptor.width = 1;
	descriptor.height = 1;
	descriptor.depth = 1;
	descriptor.arrayLength = 1;
	descriptor.usage = usage;
	auto texture = device->newTexture(descriptor);
	if (!texture) {
		throw std::runtime_error("a texture was not created");
	}
	if (texel) {
		texture->replaceRegion(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { 1, 1, 1 } }, 0, texel, 4 * sizeof(float));
	}
	return texture;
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
		auto library = device->newLibrary(program_scope_bindings_metallib, program_scope_bindings_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("read_program_scope"));
				report(pipeline != nullptr, "a kernel with resources bound at program scope gets a pipeline");
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}

				uint32_t contents[4] = { 4, 7, 9, 3 };
				auto values = device->newBuffer(contents, sizeof(contents), Indium::ResourceOptions::StorageModeShared);
				const float sourceTexel[4] = { 0.0f, 0.25f, 0.0f, 0.0f };
				const float sampledTexel[4] = { 0.0f, 0.0f, 0.5f, 0.0f };
				auto source = newTexel(device.get(), Indium::TextureUsage::ShaderRead, sourceTexel);
				auto sampled = newTexel(device.get(), Indium::TextureUsage::ShaderRead, sampledTexel);
				auto out = newTexel(device.get(), Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite, nullptr);
				auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setTexture(out, 0);
				encoder->setBuffer(values, 0, 1);
				encoder->setTexture(source, 1);
				encoder->setTexture(sampled, 2);
				encoder->setSamplerState(sampler, 0);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				float texel[4];
				std::memset(texel, 0xEE, sizeof(texel));
				out->getBytes(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { 1, 1, 1 } }, 0, texel, 4 * sizeof(float));
				std::printf("  written: %g %g %g %g\n", texel[0], texel[1], texel[2], texel[3]);
				report(texel[0] == 9.0f, "a buffer bound at program scope is read");
				report(texel[3] == 4.0f, "a second global on the same buffer index reads the same buffer");
				report(texel[1] == 0.25f, "a texture bound at program scope is read in a helper function");
				report(texel[2] == 0.5f, "a texture and a sampler bound at program scope are sampled");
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
