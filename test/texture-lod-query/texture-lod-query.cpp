// Copyright (C) 2026 Lubos Dolezel

#include "vertex.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

static bool queryLod(const std::shared_ptr<Indium::Device>& device, const std::vector<char>& bytes) {
	std::string error;
	auto library = device->newLibrary(bytes.data(), bytes.size(), &error);
	if (!library) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return false;
	}
	Indium::LibraryReflection reflection;
	reflection.functions["main"].functionType = Indium::FunctionType::Vertex;
	auto geometry = device->newLibrary(fullscreen_vertex, fullscreen_vertex_len, reflection, &error);
	if (!geometry) return false;
	Indium::RenderPipelineDescriptor descriptor;
	descriptor.vertexFunction = geometry->newFunction("main");
	descriptor.fragmentFunction = library->newFunction("l_texture2d_float");
	descriptor.colorAttachments.emplace_back();
	descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA32Float;
	auto pipeline = device->newRenderPipelineState(descriptor);
	if (!pipeline) return false;

	auto sampledDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 64, 64, true);
	sampledDescriptor.mipmapLevelCount = 2;
	auto sampled = device->newTexture(sampledDescriptor);
	Indium::SamplerDescriptor samplerDescriptor;
	samplerDescriptor.mipFilter = Indium::SamplerMipFilter::Nearest;
	auto sampler = device->newSamplerState(samplerDescriptor);

	constexpr size_t width = 16;
	auto colorDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, width, width, false);
	colorDescriptor.usage = Indium::TextureUsage::RenderTarget;
	auto color = device->newTexture(colorDescriptor);
	if (!color || !sampled || !sampler) return false;
	Indium::RenderPassDescriptor pass;
	pass.colorAttachments.emplace_back();
	pass.colorAttachments[0].texture = color;
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;

	auto queue = device->newCommandQueue();
	auto commands = queue->commandBuffer();
	auto encoder = commands->renderCommandEncoder(pass);
	encoder->setRenderPipelineState(pipeline);
	encoder->setFragmentTexture(sampled, 0);
	encoder->setFragmentSamplerState(sampler, 0);
	encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	encoder->endEncoding();
	commands->commit();
	commands->waitUntilCompleted();

	std::vector<float> pixels(width * width * 4);
	color->getBytes(Indium::Region::make2D(0, 0, width, width), 0, pixels.data(), width * 4 * sizeof(float));
	const size_t center = (width / 2 * width + width / 2) * 4;
	std::printf("clamped %g, unclamped %g\n", pixels[center], pixels[center + 1]);
	return std::abs(pixels[center] - 1.0f) < 0.05f && std::abs(pixels[center + 1] - 2.0f) < 0.05f;
}

int main(int argc, char** argv) {
	if (argc != 2) return 2;
	std::ifstream input(argv[1], std::ios::binary);
	std::vector<char> bytes(std::istreambuf_iterator<char>(input), {});
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	bool ok = false;
	if (device) {
		std::atomic<bool> polling { true };
		std::thread events([&] {
			while (polling) device->pollEvents(100000000);
		});
		try {
			ok = queryLod(device, bytes);
		} catch (const std::exception& exception) {
			std::fprintf(stderr, "%s\n", exception.what());
		}
		polling = false;
		device->wakeupEventLoop();
		events.join();
	}
	device.reset();
	Indium::finit();
	return ok ? 0 : 1;
}
