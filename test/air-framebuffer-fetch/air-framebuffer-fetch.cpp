// Copyright (C) 2026 Lubos Dolezel
//
// Draws a triangle that covers a 16x16 RGBA8 render target with the fragment function of air-framebuffer-fetch.metallib,
// which reads the colour in the target at its pixel and returns it with red and green swapped. The target starts red
// where x < 8 and blue elsewhere, loaded by the pass; afterwards it must be green where x < 8 and still blue elsewhere.
// A second draw in the same pass must read what the first wrote and swap it back.
// Prints SKIP and exits 0 without a Vulkan device.

#include "air-framebuffer-fetch.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t size = 16;
constexpr uint32_t red = 0xff0000ffu;
constexpr uint32_t green = 0xff00ff00u;
constexpr uint32_t blue = 0xffff0000u;

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

// Draws `draws` times in one pass over a target that starts as `start` and returns every pixel.
std::vector<uint32_t> draw(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const std::vector<uint32_t>& start, int draws) {
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = library->newFunction("cover");
	descriptor.fragmentFunction = library->newFunction("swap");
	descriptor.colorAttachments.emplace_back();
	descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	auto pipeline = device->newRenderPipelineState(descriptor);
	if (!pipeline) {
		throw std::runtime_error("the pipeline was not created");
	}
	auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, size, size, false);
	textureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
	auto target = device->newTexture(textureDescriptor);
	target->replaceRegion(Indium::Region::make2D(0, 0, size, size), 0, start.data(), size * 4);
	Indium::RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Load;
	pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->renderCommandEncoder(pass);
	encoder->setRenderPipelineState(pipeline);
	encoder->setCullMode(Indium::CullMode::None);
	for (int i = 0; i < draws; ++i) {
		encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	}
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<uint32_t> pixels(size * size);
	target->getBytes(Indium::Region::make2D(0, 0, size, size), 0, pixels.data(), size * 4);
	return pixels;
}

bool matches(const std::vector<uint32_t>& pixels, uint32_t left, uint32_t right) {
	for (size_t y = 0; y < size; ++y) {
		for (size_t x = 0; x < size; ++x) {
			uint32_t want = x < 8 ? left : right;
			if (pixels[y * size + x] != want) {
				std::printf("  pixel (%zu, %zu): got %08x, expected %08x\n", x, y, pixels[y * size + x], want);
				return false;
			}
		}
	}
	return true;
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
		auto library = device->newLibrary(air_framebuffer_fetch_metallib, air_framebuffer_fetch_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			std::vector<uint32_t> start(size * size);
			for (size_t i = 0; i < start.size(); ++i) {
				start[i] = i % size < 8 ? red : blue;
			}
			try {
				report(matches(draw(device.get(), queue.get(), library.get(), start, 1), green, blue), "the fragment function reads the colour the pass loaded");
				report(matches(draw(device.get(), queue.get(), library.get(), start, 2), red, blue), "a second draw reads what the first wrote");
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
