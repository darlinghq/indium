// Copyright (C) 2026 Darling Developers
//
// A render pipeline state makes the pipelines for the other fill and depth clip modes when a draw first asks for
// them, long after the encoder that first set the state. They have to be made for the render pass of the draw that
// asks, not for the pass the state was first set under: that pass belongs to the encoder that made it unless the
// device cached it, and it is destroyed with that encoder.
// The test fills the device's render pass cache so that encoders own their passes, makes a state draw under the
// pass of one encoder, destroys that encoder while a second one is alive, and draws under the second with the
// outline fill mode and depth clamping. Every pipeline made then has to name a render pass that is alive.
// It needs a device, and one that supports the outline fill mode or depth clamping; without either it prints SKIP.

#include "AAPLShaders.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

std::mutex passMutex;
std::set<VkRenderPass> livePasses;
std::atomic<unsigned> passDestructions { 0 };
std::atomic<unsigned> pipelineCreations { 0 };
std::atomic<unsigned> pipelinesOnDeadPasses { 0 };

PFN_vkCreateRenderPass originalCreateRenderPass;
VKAPI_ATTR VkResult VKAPI_CALL trackCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo* info, const VkAllocationCallbacks* allocator, VkRenderPass* renderPass) {
	auto result = originalCreateRenderPass(device, info, allocator, renderPass);
	if (result == VK_SUCCESS) {
		std::scoped_lock lock(passMutex);
		livePasses.insert(*renderPass);
	}
	return result;
}

PFN_vkDestroyRenderPass originalDestroyRenderPass;
VKAPI_ATTR void VKAPI_CALL trackDestroyRenderPass(VkDevice device, VkRenderPass renderPass, const VkAllocationCallbacks* allocator) {
	{
		std::scoped_lock lock(passMutex);
		livePasses.erase(renderPass);
	}
	++passDestructions;
	originalDestroyRenderPass(device, renderPass, allocator);
}

PFN_vkCreateGraphicsPipelines originalCreateGraphicsPipelines;
VKAPI_ATTR VkResult VKAPI_CALL checkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* allocator, VkPipeline* pipelines) {
	{
		std::scoped_lock lock(passMutex);
		for (uint32_t i = 0; i < count; ++i) {
			pipelinesOnDeadPasses += !livePasses.count(infos[i].renderPass);
		}
	}
	pipelineCreations += count;
	return originalCreateGraphicsPipelines(device, cache, count, infos, allocator, pipelines);
}

// AAPLShaders.metallib's vertexShader takes its vertices (AAPLVertex) and the viewport size in
// pixels with setVertexBytes, and fragmentShader returns the vertex color.
struct Vertex {
	float position[2];
	float padding[2];
	float color[4];
};

void drawTriangle(Indium::RenderCommandEncoder& encoder) {
	const Vertex vertices[3] {
		{ { -16, -16 }, { 0, 0 }, { 1, 0, 0, 1 } },
		{ { 16, -16 }, { 0, 0 }, { 0, 1, 0, 1 } },
		{ { 0, 16 }, { 0, 0 }, { 0, 0, 1, 1 } },
	};
	const uint32_t viewportSize[2] { 64, 64 };
	encoder.setVertexBytes(vertices, sizeof(vertices), 0);
	encoder.setVertexBytes(viewportSize, sizeof(viewportSize), 1);
	encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
}

Indium::RenderPassDescriptor singleTargetPass(const std::shared_ptr<Indium::Texture>& target) {
	Indium::RenderPassDescriptor pass {};
	Indium::RenderPassColorAttachmentDescriptor attachment {};
	attachment.texture = target;
	attachment.loadAction = Indium::LoadAction::Clear;
	attachment.storeAction = Indium::StoreAction::Store;
	attachment.clearColor = Indium::ClearColor(0, 0, 0, 0);
	pass.colorAttachments.push_back(attachment);
	return pass;
}

bool waitForPassDestruction(unsigned atLeast) {
	for (int i = 0; i < 200 && passDestructions < atLeast; ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return passDestructions >= atLeast;
}

void test(Indium::Device* device) {
	auto queue = device->newCommandQueue();
	auto makeTarget = [&]() {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 64, 64, false);
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		return device->newTexture(descriptor);
	};

	// The device caches up to 256 render passes by description; once it has that many, a pass with a description
	// it has not seen is owned by the encoder. What tells descriptions apart is the format and whether each
	// attachment is cleared (the store action is always Store), so: four attachments, each one of four formats,
	// cleared or not, 8^4 descriptions, of which 300 are made.
	{
		static const Indium::PixelFormat formats[4] {
			Indium::PixelFormat::RGBA8Unorm, Indium::PixelFormat::BGRA8Unorm, Indium::PixelFormat::RGBA16Float, Indium::PixelFormat::R8Unorm,
		};
		std::shared_ptr<Indium::Texture> targets[4][4];
		for (auto& slot: targets) {
			for (size_t format = 0; format < 4; ++format) {
				auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(formats[format], 64, 64, false);
				descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
				slot[format] = device->newTexture(descriptor);
			}
		}
		for (unsigned n = 0; n < 300; ++n) {
			Indium::RenderPassDescriptor pass {};
			unsigned rest = n;
			for (int i = 0; i < 4; ++i) {
				Indium::RenderPassColorAttachmentDescriptor attachment {};
				attachment.texture = targets[i][(rest % 8) / 2];
				attachment.loadAction = rest % 2 ? Indium::LoadAction::Clear : Indium::LoadAction::Load;
				attachment.storeAction = Indium::StoreAction::Store;
				attachment.clearColor = Indium::ClearColor(0, 0, 0, 0);
				rest /= 8;
				pass.colorAttachments.push_back(attachment);
			}
			auto commandBuffer = queue->commandBuffer();
			commandBuffer->renderCommandEncoder(pass)->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
		}
	}

	auto library = device->newLibrary(shader, shader_len);
	Indium::RenderPipelineDescriptor psoDescriptor {};
	psoDescriptor.vertexFunction = library->newFunction("vertexShader");
	psoDescriptor.fragmentFunction = library->newFunction("fragmentShader");
	psoDescriptor.colorAttachments.emplace_back();
	psoDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	auto pso = device->newRenderPipelineState(psoDescriptor);

	auto target = makeTarget();

	// the first encoder sets the state: the state's pipelines are made for its pass
	auto firstBuffer = queue->commandBuffer();
	auto first = firstBuffer->renderCommandEncoder(singleTargetPass(target));
	first->setRenderPipelineState(pso);
	drawTriangle(*first);
	first->endEncoding();
	firstBuffer->commit();
	firstBuffer->waitUntilCompleted();

	// the second encoder's pass exists before the first one's is destroyed, so it cannot reuse the handle
	auto secondBuffer = queue->commandBuffer();
	auto second = secondBuffer->renderCommandEncoder(singleTargetPass(target));

	unsigned destroyedBefore = passDestructions;
	first.reset();
	firstBuffer.reset();
	report(waitForPassDestruction(destroyedBefore + 1), "[setup] the first encoder owned its render pass and destroyed it");

	unsigned creationsBefore = pipelineCreations;
	second->setRenderPipelineState(pso);
	second->setTriangleFillMode(Indium::TriangleFillMode::Lines);
	drawTriangle(*second);
	second->setTriangleFillMode(Indium::TriangleFillMode::Fill);
	second->setDepthClipMode(Indium::DepthClipMode::Clamp);
	drawTriangle(*second);
	second->endEncoding();
	secondBuffer->commit();
	secondBuffer->waitUntilCompleted();

	if (pipelineCreations == creationsBefore) {
		std::printf("SKIP the device supports neither the outline fill mode nor depth clamping\n");
		return;
	}
	report(pipelinesOnDeadPasses == 0, "the pipelines made for the second encoder name a render pass that is alive");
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

		Indium::DynamicVK::vkCreateRenderPass.resolve();
		originalCreateRenderPass = reinterpret_cast<PFN_vkCreateRenderPass>(Indium::DynamicVK::vkCreateRenderPass.pointer);
		Indium::DynamicVK::vkCreateRenderPass.pointer = reinterpret_cast<void*>(trackCreateRenderPass);
		Indium::DynamicVK::vkDestroyRenderPass.resolve();
		originalDestroyRenderPass = reinterpret_cast<PFN_vkDestroyRenderPass>(Indium::DynamicVK::vkDestroyRenderPass.pointer);
		Indium::DynamicVK::vkDestroyRenderPass.pointer = reinterpret_cast<void*>(trackDestroyRenderPass);
		Indium::DynamicVK::vkCreateGraphicsPipelines.resolve();
		originalCreateGraphicsPipelines = reinterpret_cast<PFN_vkCreateGraphicsPipelines>(Indium::DynamicVK::vkCreateGraphicsPipelines.pointer);
		Indium::DynamicVK::vkCreateGraphicsPipelines.pointer = reinterpret_cast<void*>(checkCreateGraphicsPipelines);

		test(device.get());

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	std::printf("%s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;
}
