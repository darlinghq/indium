// Copyright (C) 2026 Lubos Dolezel
//
// Samples a two-level texture through a constant sampler with coordinates in texels (coord::pixel). Metal
// reads the base level through such a sampler; Vulkan samples with unnormalized coordinates only through a
// view of one level, so the texture has to be bound through one even though it has two levels.

#include "pixel-sampler.h"

#include <indium/indium.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#ifndef ENABLE_VALIDATION
	#define ENABLE_VALIDATION (!!getenv("INDIUM_TEST_VALIDATION"))
#endif

static constexpr size_t side = 4;

int main(int argc, char** argv) {
	Indium::init(nullptr, 0, ENABLE_VALIDATION);

	bool ok = true;

	{
		auto device = Indium::createSystemDefaultDevice();

		bool keepPollingDevice = true;
		std::thread devicePollingThread([device, &keepPollingDevice]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});

		// level 0: red is 0, 64, 128, 192 along x; level 1: red is 255
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, true);
		descriptor.mipmapLevelCount = 2;
		auto texture = device->newTexture(descriptor);
		std::vector<uint8_t> level0(side * side * 4, 0), level1((side / 2) * (side / 2) * 4, 0xff);
		for (size_t y = 0; y < side; ++y) {
			for (size_t x = 0; x < side; ++x) {
				level0[(y * side + x) * 4] = static_cast<uint8_t>(x * 64);
				level0[(y * side + x) * 4 + 3] = 0xff;
			}
		}
		texture->replaceRegion(Indium::Region::make2D(0, 0, side, side), 0, level0.data(), side * 4);
		texture->replaceRegion(Indium::Region::make2D(0, 0, side / 2, side / 2), 1, level1.data(), (side / 2) * 4);

		std::vector<float> poison(side, -1.0f);
		auto output = device->newBuffer(poison.data(), poison.size() * sizeof(float), Indium::ResourceOptions::StorageModeShared);
		auto library = device->newLibrary(pixel_sampler, pixel_sampler_len);
		auto pipeline = device->newComputePipelineState(library->newFunction("pixel_sample"));
		auto queue = device->newCommandQueue();

		auto commandBuffer = queue->commandBuffer();
		auto encoder = commandBuffer->computeCommandEncoder();
		encoder->setComputePipelineState(pipeline);
		encoder->setBuffer(output, 0, 0);
		encoder->setTexture(texture, 0);
		encoder->dispatchThreads(Indium::Size { side, 1, 1 }, Indium::Size { side, 1, 1 });
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();

		std::vector<float> result(side);
		std::memcpy(result.data(), output->contents(), result.size() * sizeof(float));
		std::cout << "texels:";
		for (size_t x = 0; x < side; ++x) {
			std::cout << " " << result[x];
			// level 1 reads 1, which is far from any of the level 0 values
			if (std::fabs(result[x] - static_cast<float>(x * 64) / 255.0f) > 0.5f / 255.0f) {
				ok = false;
			}
		}
		std::cout << std::endl;
		std::cout << (ok ? "PASS" : "FAIL") << " a coord::pixel sampler reads level 0 of a mipmapped texture at the texel it names" << std::endl;

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	return ok ? 0 : 1;
};
