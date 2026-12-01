// Copyright (C) 2026 Darling Developers
//
// A render pipeline state makes the Vulkan pipeline of a primitive topology class (points, lines, triangles) when
// the first draw of that class asks for it, not the three of them when the state is first set on an encoder:
//  - setting the state makes no pipeline, a triangle draw makes one, and more triangle draws, in this pass or in
//    another one, make no more;
//  - a line draw and a point draw make one each, the first time only;
//  - triangles still come out right, and every pipeline made is destroyed with the state.
// It needs a device. "BENCH" lines tell how many pipelines the first use of a state made and how long it took,
// for comparing builds (the driver compiles the shaders for each pipeline; run with INDIUM_PIPELINE_CACHE_DIR=off and
// the driver's own shader cache off to time a cold compile). Those numbers are not checked.

#include "AAPLShaders.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <set>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

std::atomic<unsigned> pipelineCreations { 0 };
std::atomic<unsigned> pipelineDestructions { 0 };
std::atomic<uint64_t> pipelineNanoseconds { 0 };

PFN_vkCreateGraphicsPipelines originalCreateGraphicsPipelines;
VKAPI_ATTR VkResult VKAPI_CALL countCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* allocator, VkPipeline* pipelines) {
	auto start = std::chrono::steady_clock::now();
	auto result = originalCreateGraphicsPipelines(device, cache, count, infos, allocator, pipelines);
	pipelineNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
	pipelineCreations += count;
	return result;
}

PFN_vkDestroyPipeline originalDestroyPipeline;
VKAPI_ATTR void VKAPI_CALL countDestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* allocator) {
	if (pipeline != VK_NULL_HANDLE) {
		++pipelineDestructions;
	}
	originalDestroyPipeline(device, pipeline, allocator);
}

// AAPLShaders.metallib's vertexShader takes its vertices (AAPLVertex) and the viewport size in
// pixels with setVertexBytes, and fragmentShader returns the vertex color.
struct Vertex {
	float position[2];
	float padding[2];
	float color[4];
};

struct Scene {
	Indium::Device* device;
	std::shared_ptr<Indium::CommandQueue> queue;
	std::shared_ptr<Indium::Texture> target;

	explicit Scene(Indium::Device* device): device(device), queue(device->newCommandQueue()) {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 64, 64, false);
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		target = device->newTexture(descriptor);
	}

	std::shared_ptr<Indium::RenderPipelineState> makePipelineState() {
		auto library = device->newLibrary(shader, shader_len);
		Indium::RenderPipelineDescriptor psoDescriptor {};
		psoDescriptor.vertexFunction = library->newFunction("vertexShader");
		psoDescriptor.fragmentFunction = library->newFunction("fragmentShader");
		psoDescriptor.colorAttachments.emplace_back();
		psoDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		return device->newRenderPipelineState(psoDescriptor);
	}

	// A pass that sets `pso` and then runs `draws` with the encoder; returns after the pass has completed.
	template<typename Draws>
	void pass(const std::shared_ptr<Indium::RenderPipelineState>& pso, Draws&& draws) {
		Indium::RenderPassDescriptor pass {};
		Indium::RenderPassColorAttachmentDescriptor attachment {};
		attachment.texture = target;
		attachment.loadAction = Indium::LoadAction::Clear;
		attachment.storeAction = Indium::StoreAction::Store;
		attachment.clearColor = Indium::ClearColor(0, 0, 0, 0);
		pass.colorAttachments.push_back(attachment);

		auto commandBuffer = queue->commandBuffer();
		auto encoder = commandBuffer->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(pso);
		draws(*encoder);
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();
	}
};

// Draws one color over each quadrant of the 64x64 target as two triangles.
void drawQuadrants(Indium::RenderCommandEncoder& encoder) {
	static const float colors[4][4] { { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 }, { 1, 1, 1, 1 } };
	const uint32_t viewportSize[2] { 64, 64 };
	for (size_t q = 0; q < 4; ++q) {
		float x0 = (q & 1) ? 0 : -32, y0 = (q & 2) ? 0 : -32;
		const float corners[6][2] { { x0, y0 }, { x0 + 32, y0 }, { x0, y0 + 32 }, { x0 + 32, y0 }, { x0 + 32, y0 + 32 }, { x0, y0 + 32 } };
		Vertex vertices[6];
		for (size_t v = 0; v < 6; ++v) {
			vertices[v] = Vertex { { corners[v][0], corners[v][1] }, { 0, 0 }, { colors[q][0], colors[q][1], colors[q][2], colors[q][3] } };
		}
		encoder.setVertexBytes(vertices, sizeof(vertices), 0);
		encoder.setVertexBytes(viewportSize, sizeof(viewportSize), 1);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 6);
	}
}

void drawOther(Indium::RenderCommandEncoder& encoder, Indium::PrimitiveType type) {
	Vertex vertices[2] {};
	vertices[1].position[0] = 8;
	const uint32_t viewportSize[2] { 64, 64 };
	encoder.setVertexBytes(vertices, sizeof(vertices), 0);
	encoder.setVertexBytes(viewportSize, sizeof(viewportSize), 1);
	encoder.drawPrimitives(type, 0, 2);
}

void test(Indium::Device* device) {
	Scene scene(device);
	auto pso = scene.makePipelineState();

	unsigned before = pipelineCreations;
	auto start = std::chrono::steady_clock::now();
	uint64_t nanosecondsBefore = pipelineNanoseconds;

	unsigned afterSetting = 0;
	scene.pass(pso, [&](Indium::RenderCommandEncoder& encoder) {
		afterSetting = pipelineCreations - before;
		drawQuadrants(encoder);
	});
	double firstUse = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	unsigned afterTriangles = pipelineCreations - before;
	double compile = (pipelineNanoseconds - nanosecondsBefore) / 1e6;

	std::vector<uint32_t> pixels(64 * 64);
	scene.target->getBytes(Indium::Region::make2D(0, 0, 64, 64), 0, pixels.data(), 64 * 4);
	std::set<uint32_t> seen;
	for (size_t y: { 16, 48 }) {
		for (size_t x: { 16, 48 }) {
			seen.insert(pixels[y * 64 + x]);
		}
	}
	report(seen == std::set<uint32_t> { 0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff }, "triangles are drawn in their colors");
	report(afterSetting == 0, "setting a render pipeline state on an encoder makes no pipeline");
	report(afterTriangles == 1, "the first triangle draws make one pipeline");

	std::printf("BENCH first use of a render pipeline state drawing triangles: %u vkCreateGraphicsPipelines, %.1f ms of them, %.1f ms for the pass\n",
		afterTriangles, compile, firstUse);

	scene.pass(pso, [](Indium::RenderCommandEncoder& encoder) { drawQuadrants(encoder); });
	report(pipelineCreations - before == 1, "triangle draws in another pass with the same state make no more");

	scene.pass(pso, [](Indium::RenderCommandEncoder& encoder) { drawOther(encoder, Indium::PrimitiveType::Line); });
	report(pipelineCreations - before == 2, "the first line draws make the pipeline of the line class");
	scene.pass(pso, [](Indium::RenderCommandEncoder& encoder) {
		drawOther(encoder, Indium::PrimitiveType::LineStrip);
		drawOther(encoder, Indium::PrimitiveType::Line);
	});
	report(pipelineCreations - before == 2, "a line strip is the same class, and more lines make no more");

	scene.pass(pso, [](Indium::RenderCommandEncoder& encoder) { drawOther(encoder, Indium::PrimitiveType::Point); });
	report(pipelineCreations - before == 3, "the first point draws make the pipeline of the point class");

	scene.pass(pso, [](Indium::RenderCommandEncoder& encoder) {
		drawQuadrants(encoder);
		drawOther(encoder, Indium::PrimitiveType::Point);
		drawOther(encoder, Indium::PrimitiveType::Line);
	});
	report(pipelineCreations - before == 3, "all three classes in one pass make no more");

	// a state that is set and never drawn with makes nothing
	unsigned unused = pipelineCreations;
	auto idle = scene.makePipelineState();
	scene.pass(idle, [](Indium::RenderCommandEncoder&) {});
	report(pipelineCreations == unused, "a state that draws nothing makes no pipeline");

	pso.reset();
	idle.reset();
	// the command buffers that used the states are released by the time the queue is idle
	for (int i = 0; i < 100 && pipelineDestructions < pipelineCreations; ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	report(pipelineDestructions == pipelineCreations, "every pipeline that was made is destroyed with its state");
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			return 0;
		}

		bool keepPollingDevice = true;
		std::thread devicePollingThread([device, &keepPollingDevice]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});

		Indium::DynamicVK::vkCreateGraphicsPipelines.resolve();
		originalCreateGraphicsPipelines = reinterpret_cast<PFN_vkCreateGraphicsPipelines>(Indium::DynamicVK::vkCreateGraphicsPipelines.pointer);
		Indium::DynamicVK::vkCreateGraphicsPipelines.pointer = reinterpret_cast<void*>(countCreateGraphicsPipelines);
		Indium::DynamicVK::vkDestroyPipeline.resolve();
		originalDestroyPipeline = reinterpret_cast<PFN_vkDestroyPipeline>(Indium::DynamicVK::vkDestroyPipeline.pointer);
		Indium::DynamicVK::vkDestroyPipeline.pointer = reinterpret_cast<void*>(countDestroyPipeline);

		test(device.get());

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	std::printf("%s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;
}
