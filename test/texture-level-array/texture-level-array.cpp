// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of texture-level-array.metallib on an 8x8 writable texture with 4 levels, telling it to read
// level 1, and checks that level 2 holds level 1 halved, that the other levels are untouched and that the number of
// levels and the size of level 1 were reported (see shadersrc/texture-level-array.ll).
// Prints SKIP and exits 0 without a Vulkan device.

#include "texture-level-array.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

constexpr size_t levels = 4;

size_t levelSize(size_t level) {
	return 8 >> level;
}

// the texels the levels start with: level 1 has the same value in each 2x2 block, so it halves into one texel each
// whichever thread of the block writes last; levels 2 and 3 are -1 and level 0 is 100 + x
float initial(size_t level, size_t x, size_t y) {
	switch (level) {
		case 0: return 100.0f + x;
		case 1: return static_cast<float>(x / 2 + 10 * (y / 2));
		default: return -1.0f;
	}
}

std::vector<float> texels(size_t level, float (*value)(size_t, size_t, size_t)) {
	std::vector<float> data(levelSize(level) * levelSize(level) * 4);
	for (size_t y = 0; y < levelSize(level); ++y) {
		for (size_t x = 0; x < levelSize(level); ++x) {
			for (size_t c = 0; c < 4; ++c) {
				data[(y * levelSize(level) + x) * 4 + c] = value(level, x, y) + c;
			}
		}
	}
	return data;
}

float expected(size_t level, size_t x, size_t y) {
	return level == 2 ? static_cast<float>(x + 10 * y) : initial(level, x, y);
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
		auto library = device->newLibrary(texture_level_array_metallib, texture_level_array_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("halve"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				Indium::TextureDescriptor descriptor {};
				descriptor.textureType = Indium::TextureType::e2D;
				descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
				descriptor.width = 8;
				descriptor.height = 8;
				descriptor.mipmapLevelCount = levels;
				descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
				auto texture = device->newTexture(descriptor);
				for (size_t level = 0; level < levels; ++level) {
					auto data = texels(level, initial);
					texture->replaceRegion(Indium::Region::make2D(0, 0, levelSize(level), levelSize(level)), level, data.data(), levelSize(level) * 16);
				}
				const uint32_t readLevel = 1;
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto levelBuffer = device->newBuffer(&readLevel, sizeof(readLevel), shared);
				const uint32_t unset[3] = { 0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee };
				auto outBuffer = device->newBuffer(unset, sizeof(unset), shared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setTexture(texture, 0);
				encoder->setBuffer(levelBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->dispatchThreads(Indium::Size { 4, 4, 1 }, Indium::Size { 4, 4, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				uint32_t out[3];
				std::memcpy(out, outBuffer->contents(), sizeof(out));
				if (out[0] != levels || out[1] != 4 || out[2] != 4) {
					std::printf("  levels %u, width %u, height %u\n", out[0], out[1], out[2]);
				}
				report(out[0] == levels, "get_num_mip_levels() of a texture bound per level");
				report(out[1] == 4 && out[2] == 4, "get_width(level) and get_height(level) give the size of that level");

				for (size_t level = 0; level < levels; ++level) {
					std::vector<float> data(levelSize(level) * levelSize(level) * 4);
					texture->getBytes(Indium::Region::make2D(0, 0, levelSize(level), levelSize(level)), level, data.data(), levelSize(level) * 16);
					auto want = texels(level, [](size_t l, size_t x, size_t y) { return expected(l, x, y); });
					bool ok = data == want;
					for (size_t i = 0; i < data.size() && !ok; ++i) {
						if (data[i] != want[i]) {
							std::printf("  level %zu, float %zu: got %g, expected %g\n", level, i, data[i], want[i]);
							break;
						}
					}
					report(ok, level == 2 ? "level 2 holds level 1, read and written at levels known when the kernel runs" : "level " + std::to_string(level) + " is unchanged");
				}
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
