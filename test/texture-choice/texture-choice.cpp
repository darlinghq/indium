// Copyright (C) 2026 Lubos Dolezel
//
// Runs each kernel of texture-choice.metallib with the choice 0 and 1 and checks what it wrote (see
// shadersrc/texture-choice.ll). Texture a is 4x4 and holds (1, 2, 3, 4) in every texel, texture b is 8x8 and holds
// (5, 6, 7, 8); the third texture is not set.
// Prints SKIP and exits 0 without a Vulkan device.

#include "texture-choice.h"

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
		auto library = device->newLibrary(texture_choice_metallib, texture_choice_metallib_len);
		report(library != nullptr, "the library loads");

		auto makeTexture = [&](size_t size, float first) {
			Indium::TextureDescriptor descriptor {};
			descriptor.textureType = Indium::TextureType::e2D;
			descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
			descriptor.width = size;
			descriptor.height = size;
			descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
			auto texture = device->newTexture(descriptor);
			std::vector<float> texels(size * size * 4);
			for (size_t i = 0; i < texels.size(); ++i) {
				texels[i] = first + static_cast<float>(i % 4);
			}
			texture->replaceRegion(Indium::Region::make2D(0, 0, size, size), 0, texels.data(), size * 16);
			return texture;
		};

		auto run = [&](const char* kernel, uint32_t choice, std::vector<float> expected, const std::string& what) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				auto a = makeTexture(4, 1.0f);
				auto b = makeTexture(8, 5.0f);
				std::vector<float> out(8, -1.0f);
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto indexBuffer = device->newBuffer(&choice, sizeof(choice), shared);
				auto outBuffer = device->newBuffer(out.data(), out.size() * sizeof(float), shared);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setTexture(a, 0);
				encoder->setTexture(b, 1);
				encoder->setBuffer(indexBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				std::memcpy(out.data(), outBuffer->contents(), out.size() * sizeof(float));
				expected.resize(out.size(), -1.0f);
				bool ok = out == expected;
				for (size_t i = 0; i < out.size() && !ok; ++i) {
					if (out[i] != expected[i]) {
						std::printf("  %s (choice %u): float %zu is %g, expected %g\n", kernel, choice, i, out[i], expected[i]);
						break;
					}
				}
				report(ok, std::string(kernel) + " (choice " + std::to_string(choice) + "): " + what);
			} catch (const std::exception& e) {
				report(false, std::string(kernel) + ": " + e.what());
			}
		};

		if (library) {
			run("select_texture", 0, { 1, 2, 3, 4 }, "a select of textures reads the one chosen");
			run("select_texture", 1, { 5, 6, 7, 8 }, "a select of textures reads the one chosen");
			run("phi_texture", 0, { 1, 2, 3, 4, 4 }, "a phi of textures reads and measures the one chosen");
			run("phi_texture", 1, { 5, 6, 7, 8, 8 }, "a phi of textures reads and measures the one chosen");
			// the null texture has no texels, and an unset texture is null
			run("null_texture", 0, { 1, 1, 0, 0, 0, 0, 0 }, "the null texture is null and reads as zero; an unset texture is null");
			run("null_texture", 1, { 0, 1, 0, 1, 2, 3, 4 }, "a bound texture chosen over the null texture is not null");
			run("local_choice", 0, { 2, 6 }, "a phi and a select of pointers into local arrays read the one chosen");
			run("local_choice", 1, { 6, 3 }, "a phi and a select of pointers into local arrays read the one chosen");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
