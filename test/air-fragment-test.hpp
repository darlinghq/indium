// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include "air-function-test.hpp"

#include <array>
#include <vector>

namespace AirTest {

using Pixel = std::array<float, 4>;

template<typename Bind>
std::vector<Pixel> draw(Device& gpu, const std::shared_ptr<Indium::Function>& vertex,
	const std::shared_ptr<Indium::Function>& fragment, size_t width, size_t height,
	size_t samples, Indium::PrimitiveType primitive, size_t vertices, Bind bind) {
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = vertex;
	descriptor.fragmentFunction = fragment;
	descriptor.rasterSampleCount = samples;
	descriptor.colorAttachments.emplace_back().pixelFormat = Indium::PixelFormat::RGBA32Float;
	auto pipeline = gpu.device->newRenderPipelineState(descriptor);

	auto color = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, width, height, false);
	color.usage = Indium::TextureUsage::RenderTarget;
	color.resourceOptions = Indium::ResourceOptions::StorageModeShared;
	auto output = gpu.device->newTexture(color);
	auto target = output;
	if (samples > 1) {
		color.textureType = Indium::TextureType::e2DMultisample;
		color.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
		color.sampleCount = samples;
		target = gpu.device->newTexture(color);
	}
	Indium::RenderPassDescriptor pass {};
	auto& attachment = pass.colorAttachments.emplace_back();
	attachment.texture = target;
	attachment.loadAction = Indium::LoadAction::Clear;
	attachment.clearColor = Indium::ClearColor(-1, -1, -1, -1);
	attachment.storeAction = Indium::StoreAction::Store;
	if (samples > 1) {
		attachment.resolveTexture = output;
		attachment.storeAction = Indium::StoreAction::MultisampleResolve;
	}
	auto command = gpu.queue->commandBuffer();
	auto encoder = command->renderCommandEncoder(pass);
	encoder->setRenderPipelineState(pipeline);
	bind(*encoder);
	encoder->drawPrimitives(primitive, 0, vertices);
	encoder->endEncoding();
	gpu.complete(command);
	std::vector<Pixel> pixels(width * height);
	output->getBytes(Indium::Region::make2D(0, 0, width, height), 0, pixels.data(), width * sizeof(Pixel));
	return pixels;
}

}
