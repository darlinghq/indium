// Copyright (C) 2026 Lubos Dolezel
//
// Draws a triangle that covers the render target with the fragment functions of front-facing.metallib, which
// colour a fragment green when its front_facing argument says it is a front face and red otherwise, once with
// each front-facing winding. The triangle's vertices are counter-clockwise on the screen, so it is a back face
// with the clockwise winding (Metal's default) and a front face with the counter-clockwise one. One function
// takes the argument as an i8 and tests its low bit, the other as an i1.
// Prints SKIP and exits 0 without a Vulkan device.

#include "front-facing.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t size = 8;
constexpr uint32_t green = 0xff00ff00u;
constexpr uint32_t red = 0xff0000ffu;

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

// Draws with `fragment` and `winding` and returns every pixel of the RGBA8 target.
std::vector<uint32_t> draw(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* fragment, Indium::Winding winding) {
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
	encoder->setFrontFacingWinding(winding);
	encoder->setCullMode(Indium::CullMode::None);
	encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<uint32_t> pixels(size * size);
	target->getBytes(Indium::Region::make2D(0, 0, size, size), 0, pixels.data(), size * 4);
	return pixels;
}

void check(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library, const char* fragment, Indium::Winding winding, bool front) {
	std::string what = std::string(fragment) + ": " + (front ? "a front face" : "a back face") + " with the " +
		(winding == Indium::Winding::Clockwise ? "clockwise" : "counter-clockwise") + " winding";
	try {
		auto pixels = draw(device, queue, library, fragment, winding);
		uint32_t want = front ? green : red;
		bool ok = true;
		for (size_t i = 0; i < pixels.size(); ++i) {
			if (pixels[i] != want) {
				std::printf("  pixel %zu: got %08x, expected %08x\n", i, pixels[i], want);
				ok = false;
				break;
			}
		}
		report(ok, what);
	} catch (const std::exception& e) {
		report(false, what + ": " + e.what());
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
		auto library = device->newLibrary(front_facing_metallib, front_facing_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			for (auto fragment: { "byte_front_facing", "bool_front_facing" }) {
				check(device.get(), queue.get(), library.get(), fragment, Indium::Winding::Clockwise, false);
				check(device.get(), queue.get(), library.get(), fragment, Indium::Winding::CounterClockwise, true);
			}
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
