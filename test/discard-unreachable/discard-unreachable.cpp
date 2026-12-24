// Copyright (C) 2026 Lubos Dolezel
//
// Draws a triangle that covers a 16x16 render target, cleared to transparent black, with each fragment function of
// discard-unreachable.metallib, and checks which pixels were discarded (still clear) and which were coloured:
//   simple: discarded where x < 8, green elsewhere
//   nested: discarded where x < 8 and y < 8, a quarter green where x < 8 and y >= 8, green elsewhere
//   inloop: discarded where x < 3, green elsewhere
// Prints SKIP and exits 0 without a Vulkan device.

#include "discard-unreachable.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t size = 16;
constexpr uint32_t clear = 0x00000000u;
constexpr uint32_t green = 0xff00ff00u;
constexpr uint32_t quarterGreen = 0xff004000u;

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

// Draws with `fragment` and returns every pixel of the RGBA8 target.
std::vector<uint32_t> draw(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* fragment) {
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = library->newFunction("cover");
	descriptor.fragmentFunction = library->newFunction(fragment);
	descriptor.colorAttachments.emplace_back();
	descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	auto pipeline = device->newRenderPipelineState(descriptor);
	if (!pipeline) {
		throw std::runtime_error("the pipeline was not created");
	}
	auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, size, size, false);
	textureDescriptor.usage = Indium::TextureUsage::RenderTarget;
	auto target = device->newTexture(textureDescriptor);
	Indium::RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
	pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->renderCommandEncoder(pass);
	encoder->setRenderPipelineState(pipeline);
	encoder->setCullMode(Indium::CullMode::None);
	encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<uint32_t> pixels(size * size);
	target->getBytes(Indium::Region::make2D(0, 0, size, size), 0, pixels.data(), size * 4);
	return pixels;
}

void check(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* fragment, std::function<uint32_t(size_t, size_t)> expected) {
	try {
		auto pixels = draw(device, queue, library, fragment);
		bool ok = true;
		for (size_t y = 0; y < size && ok; ++y) {
			for (size_t x = 0; x < size; ++x) {
				uint32_t want = expected(x, y);
				if (pixels[y * size + x] != want) {
					std::printf("  pixel (%zu, %zu): got %08x, expected %08x\n", x, y, pixels[y * size + x], want);
					ok = false;
					break;
				}
			}
		}
		report(ok, std::string(fragment) + ": the discarded fragments are left clear and the others coloured");
	} catch (const std::exception& e) {
		report(false, std::string(fragment) + ": " + e.what());
	}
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
		auto library = device->newLibrary(discard_unreachable_metallib, discard_unreachable_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			check(device.get(), queue.get(), library.get(), "simple", [](size_t x, size_t) { return x < 8 ? clear : green; });
			check(device.get(), queue.get(), library.get(), "nested", [](size_t x, size_t y) { return x >= 8 ? green : (y < 8 ? clear : quarterGreen); });
			check(device.get(), queue.get(), library.get(), "inloop", [](size_t x, size_t) { return x < 3 ? clear : green; });
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
