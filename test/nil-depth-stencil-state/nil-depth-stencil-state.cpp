// Copyright (C) 2026 Lubos Dolezel
//
// Binding no depth-stencil state (nil in Metal) restores the default state: no depth or stencil test and no depth
// writes. Prints SKIP and exits 0 without a Vulkan device.

#include "graphics-spv.h"

#include <indium/indium.hpp>

#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

constexpr size_t size = 16;

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto all = Indium::copyAllDevices();
		if (all.empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		Indium::LibraryReflection reflection;
		reflection.functions["coverVertex"].functionType = Indium::FunctionType::Vertex;
		reflection.functions["redFragment"].functionType = Indium::FunctionType::Fragment;
		auto library = device->newLibrary(graphics_spv, graphics_spv_len, reflection, nullptr);
		report(library != nullptr, "the module loads");
		if (library) {
			Indium::RenderPipelineDescriptor pipelineDescriptor {};
			pipelineDescriptor.vertexFunction = library->newFunction("coverVertex");
			pipelineDescriptor.fragmentFunction = library->newFunction("redFragment");
			pipelineDescriptor.colorAttachments.emplace_back();
			pipelineDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
			pipelineDescriptor.depthAttachmentPixelFormat = Indium::PixelFormat::Depth32Float;
			auto pipeline = device->newRenderPipelineState(pipelineDescriptor);

			// the triangle is at depth 0.5 and the depth is cleared to 0.25, so this test rejects every fragment
			Indium::DepthStencilDescriptor depthDescriptor {};
			depthDescriptor.depthCompareFunction = Indium::CompareFunction::Less;
			depthDescriptor.depthWriteEnabled = true;
			auto rejecting = device->newDepthStencilState(depthDescriptor);

			auto colorDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, size, size, false);
			colorDescriptor.usage = Indium::TextureUsage::RenderTarget;
			auto color = device->newTexture(colorDescriptor);
			auto depthTextureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, size, size, false);
			depthTextureDescriptor.usage = Indium::TextureUsage::RenderTarget;
			depthTextureDescriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
			auto depth = device->newTexture(depthTextureDescriptor);

			auto draw = [&](bool resetToNone) {
				Indium::RenderPassDescriptor pass {};
				pass.colorAttachments.emplace_back();
				pass.colorAttachments[0].texture = color;
				pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
				pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
				pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
				pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor();
				pass.depthAttachment->texture = depth;
				pass.depthAttachment->clearDepth = 0.25;
				pass.depthAttachment->loadAction = Indium::LoadAction::Clear;
				pass.depthAttachment->storeAction = Indium::StoreAction::DontCare;

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->renderCommandEncoder(pass);
				encoder->setRenderPipelineState(pipeline);
				encoder->setDepthStencilState(rejecting);
				if (resetToNone) {
					encoder->setDepthStencilState(nullptr);
				}
				encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<uint32_t> pixels(size * size);
				color->getBytes(Indium::Region::make2D(0, 0, size, size), 0, pixels.data(), size * 4);
				return pixels[size * size / 2 + size / 2];
			};
			report(draw(false) == 0, "the depth test of a bound state rejects the triangle");
			report(draw(true) == 0xFF0000FF, "binding no state afterwards draws the triangle without a depth test");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	return failures ? 1 : 0;
}
