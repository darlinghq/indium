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

struct Test {
	size_t size, levels;
	Indium::SamplerMipFilter mipFilter;
	float lodMin, lodMax;
	size_t maxAnisotropy;
	float clamped, unclamped;
};

// The target is 16 pixels wide and shows the whole texture. The results for these sampler states are the ones
// calculate_clamped_lod and calculate_unclamped_lod give on macOS 27.3 (Apple M2).
static const Test tests[] = {
	{ 64, 2, Indium::SamplerMipFilter::Nearest, 0, 1000, 1, 1, 2 },
	{ 64, 7, Indium::SamplerMipFilter::Nearest, 0, 1000, 1, 2, 2 },
	{ 64, 7, Indium::SamplerMipFilter::Linear, 0, 1000, 1, 2, 2 },
	{ 64, 7, Indium::SamplerMipFilter::NotMipmapped, 0, 1000, 1, 0, 2 },
	{ 64, 7, Indium::SamplerMipFilter::NotMipmapped, 3, 4, 1, 0, 2 },
	{ 64, 7, Indium::SamplerMipFilter::Linear, 0, 1000, 16, 2, 2 },
	{ 64, 7, Indium::SamplerMipFilter::Linear, 3, 4, 8, 3, 2 },
	{ 40, 6, Indium::SamplerMipFilter::Linear, 0, 1000, 1, 1.32f, 1.32f },
	{ 40, 6, Indium::SamplerMipFilter::Nearest, 0, 1000, 1, 1, 1.32f },
	{ 40, 6, Indium::SamplerMipFilter::Linear, 1, 1.25f, 1, 1.25f, 1.32f },
};

static bool queryLod(const std::shared_ptr<Indium::Device>& device, const std::vector<char>& bytes, const Test& test) {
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

	auto sampledDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, test.size, test.size, true);
	sampledDescriptor.mipmapLevelCount = test.levels;
	auto sampled = device->newTexture(sampledDescriptor);
	Indium::SamplerDescriptor samplerDescriptor;
	samplerDescriptor.mipFilter = test.mipFilter;
	samplerDescriptor.lodMinClamp = test.lodMin;
	samplerDescriptor.lodMaxClamp = test.lodMax;
	samplerDescriptor.maxAnisotropy = test.maxAnisotropy;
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
	const bool ok = std::abs(pixels[center] - test.clamped) < 0.05f && std::abs(pixels[center + 1] - test.unclamped) < 0.05f;
	std::printf("%s: clamped %g (expected %g), unclamped %g (expected %g)\n", ok ? "ok" : "FAILED", pixels[center], test.clamped,
		pixels[center + 1], test.unclamped);
	return ok;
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
			ok = true;
			for (const auto& test : tests) ok = queryLod(device, bytes, test) && ok;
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
