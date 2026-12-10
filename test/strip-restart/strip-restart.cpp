// SPDX-License-Identifier: 0BSD
// Metal restarts line and triangle strips at the all-ones index of an indexed draw (0xFFFF for 16-bit indices,
// 0xFFFFFFFF for 32-bit ones). Draws two quads as one indexed triangle strip split by the restart index, and checks
// that the gap between them stays clear: without the restart, the all-ones index is drawn as an ordinary vertex and
// the strip's triangles reach it across the gap. A line strip split the same way must not draw its connecting line.
#include "strip-spv.h"
#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <thread>
#include <vector>

namespace {
struct Shutdown {
	~Shutdown() { Indium::finit(); }
};

class EventPump {
	std::shared_ptr<Indium::Device> device;
	std::atomic<bool> running { true };
	std::thread thread;
public:
	explicit EventPump(std::shared_ptr<Indium::Device> value) : device(value), thread([this] {
		while (running.load()) device->pollEvents(UINT64_MAX);
	}) {}
	~EventPump() {
		running.store(false);
		device->wakeupEventLoop();
		thread.join();
	}
};

constexpr size_t width = 40, height = 20;
constexpr uint32_t red = 0xff0000ffu, black = 0xff000000u;

// Normalized x of the quads (see strip.metal) mapped to pixel columns of the 40-pixel target.
bool inQuad(size_t x) {
	double ndc = (x + 0.5) / width * 2.0 - 1.0;
	return (ndc > -0.9 && ndc < -0.3) || (ndc > 0.2 && ndc < 0.8);
}
bool inGap(size_t x) {
	double ndc = (x + 0.5) / width * 2.0 - 1.0;
	return ndc > -0.25 && ndc < 0.15;
}

int run() {
	auto device = Indium::createSystemDefaultDevice();
	if (!device) {
		std::puts("SKIP strip-restart: no Vulkan device");
		return 77;
	}
	std::printf("device: %s\n", device->name().c_str());
	EventPump pump(device);
	auto queue = device->newCommandQueue();
	Indium::LibraryReflection reflection;
	reflection.functions["stripVertex"].functionType = Indium::FunctionType::Vertex;
	reflection.functions["stripFragment"].functionType = Indium::FunctionType::Fragment;
	std::string error;
	auto library = device->newLibrary(strip_spv, strip_spv_len, reflection, &error);
	if (!library) {
		std::fprintf(stderr, "FAIL strip shader: %s\n", error.c_str());
		return 1;
	}
	Indium::RenderPipelineDescriptor pipelineDescriptor {};
	pipelineDescriptor.vertexFunction = library->newFunction("stripVertex");
	pipelineDescriptor.fragmentFunction = library->newFunction("stripFragment");
	pipelineDescriptor.colorAttachments.emplace_back();
	pipelineDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	auto pipeline = device->newRenderPipelineState(pipelineDescriptor);
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, width, height, false);
	descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
	auto target = device->newTexture(descriptor);

	auto draw = [&](Indium::PrimitiveType type, Indium::IndexType indexType, const void* indices, size_t indexBytes, size_t count) {
		auto indexBuffer = device->newBuffer(indices, indexBytes, Indium::ResourceOptions::StorageModeShared);
		Indium::RenderPassDescriptor pass {};
		pass.colorAttachments.emplace_back();
		pass.colorAttachments[0].texture = target;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 1);
		auto command = queue->commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(pipeline);
		encoder->drawIndexedPrimitives(type, count, indexType, indexBuffer, 0);
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		std::vector<uint32_t> pixels(width * height);
		target->getBytes(Indium::Region::make2D(0, 0, width, height), 0, pixels.data(), width * 4);
		return pixels;
	};

	unsigned failures = 0;
	auto checkTriangles = [&](const char* name, const std::vector<uint32_t>& pixels) {
		unsigned gapLit = 0, quadMissing = 0;
		for (size_t y = 6; y < 14; ++y) for (size_t x = 0; x < width; ++x) {
			auto pixel = pixels[y * width + x];
			if (inGap(x)) gapLit += pixel != black;
			if (inQuad(x)) quadMissing += pixel != red;
		}
		std::printf("%s %s: %u gap pixels drawn, %u quad pixels missing\n", gapLit || quadMissing ? "FAIL" : "PASS", name, gapLit, quadMissing);
		failures += gapLit || quadMissing;
	};

	const uint16_t strip16[] = { 0, 1, 2, 3, 0xffff, 4, 5, 6, 7 };
	checkTriangles("triangle strip, 16-bit indices", draw(Indium::PrimitiveType::TriangleStrip, Indium::IndexType::UInt16, strip16, sizeof(strip16), 9));
	const uint32_t strip32[] = { 0, 1, 2, 3, 0xffffffffu, 4, 5, 6, 7 };
	checkTriangles("triangle strip, 32-bit indices", draw(Indium::PrimitiveType::TriangleStrip, Indium::IndexType::UInt32, strip32, sizeof(strip32), 9));

	// The bottom edges of both quads as one line strip: the restart must leave the gap between them empty.
	const uint16_t lines16[] = { 0, 1, 0xffff, 4, 5 };
	auto lines = draw(Indium::PrimitiveType::LineStrip, Indium::IndexType::UInt16, lines16, sizeof(lines16), 5);
	unsigned gapLit = 0, drawn = 0;
	for (size_t y = 0; y < height; ++y) for (size_t x = 0; x < width; ++x) {
		auto pixel = lines[y * width + x];
		drawn += pixel != black;
		if (inGap(x)) gapLit += pixel != black;
	}
	bool lineFail = gapLit || drawn == 0;
	std::printf("%s line strip, 16-bit indices: %u pixels drawn, %u in the gap\n", lineFail ? "FAIL" : "PASS", drawn, gapLit);
	failures += lineFail;
	return failures ? 1 : 0;
}
}

int main() {
	Indium::init(nullptr, 0, false);
	Shutdown shutdown;
	try {
		return run();
	} catch (const std::exception& error) {
		std::fprintf(stderr, "FAIL strip-restart: %s\n", error.what());
		return 1;
	}
}
