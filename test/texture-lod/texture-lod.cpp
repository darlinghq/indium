// Copyright (C) 2026 Lubos Dolezel

#include "../air-fragment-test.hpp"
#include "lod.h"
#include "lod-source.h"
#include "quad.h"
#include "sampler-array.h"

#include <indium/device.private.hpp>
#include <indium/library.private.hpp>
#include <iridium/iridium.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

constexpr size_t side = 8;


struct Case {
	const char* entry;
	Indium::TextureType type;
	bool depth;
	bool cube;
};

void check(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& library, const Case& test, bool source, size_t anisotropy = 4) {

	Indium::LibraryReflection reflection;
	auto& info = reflection.functions["main"];
	info.functionType = Indium::FunctionType::Vertex;
	info.stageInterface.emplace_back();
	info.stageInterface.back().name = "uv";
	info.stageInterface.back().type = source ? "float2" : "Dv2_f";
	auto vertexLibrary = gpu.device->newLibrary(lod_quad_spv, lod_quad_spv_len, reflection);
	for (size_t texelWidth: { 4u, 19u, 128u }) {
		float lod = std::log2(float(texelWidth) / side);
		size_t width = test.cube ? texelWidth * 2 : texelWidth;
		auto desc = Indium::TextureDescriptor::texture2DDescriptor(
			test.depth ? Indium::PixelFormat::Depth32Float : Indium::PixelFormat::RGBA8Unorm, width, width, false);
		desc.textureType = test.type;
		desc.depth = test.type == Indium::TextureType::e3D ? 4 : 1;
		desc.arrayLength = test.type == Indium::TextureType::e2DArray || test.type == Indium::TextureType::eCubeArray ? 2 : 1;
		desc.mipmapLevelCount = 3;
		auto texture = gpu.device->newTexture(desc);
		for (auto mipFilter: { Indium::SamplerMipFilter::Nearest, Indium::SamplerMipFilter::Linear, Indium::SamplerMipFilter::NotMipmapped }) {
			for (bool clamp: { false, true }) {
				Indium::SamplerDescriptor samplerDesc {};
				samplerDesc.mipFilter = mipFilter;
				samplerDesc.maxAnisotropy = anisotropy;
				samplerDesc.lodMinClamp = clamp ? 0.5f : 0;
				samplerDesc.lodMaxClamp = clamp ? 1.0f : 4;
				auto sampler = gpu.device->newSamplerState(samplerDesc);
				auto vertex = vertexLibrary->newFunction("main");
				auto pixels = AirTest::draw(gpu, vertex, library->newFunction(test.entry), side, side, 1,
					Indium::PrimitiveType::TriangleStrip, 4, [&](auto& encoder) {
						encoder.setFragmentTexture(texture, 0);
						encoder.setFragmentSamplerState(sampler, 0);
					});
				float maxLod = std::min({ 2.0f, samplerDesc.lodMaxClamp, static_cast<float>(anisotropy) });
				float expected = std::clamp(lod, samplerDesc.lodMinClamp, maxLod);
				auto pixel = pixels.front();
				if (!(std::abs(pixel[0] - expected) < 0.07f && std::abs(pixel[1] - lod) < 0.07f)) {
					std::fprintf(stderr, "%s lod %g filter %u clamp %d: got (%g,%g), expected (%g,%g)\n", test.entry, lod,
						unsigned(mipFilter), clamp, pixel[0], pixel[1], expected, lod);
					throw std::runtime_error("texture LOD readback differs");
				}
			}
		}
	}
	std::printf("PASS %s\n", test.entry);
}

void checkSamplerArrayRefusal(AirTest::Device& gpu) {
	Indium::LibraryReflection reflection;
	auto& info = reflection.functions["main"];
	info.functionType = Indium::FunctionType::Vertex;
	info.stageInterface.push_back({ "uv", "float2", 0 });
	auto vertices = gpu.device->newLibrary(lod_quad_spv, lod_quad_spv_len, reflection);

	reflection.metalTextureLodQueries = true;
	info.functionType = Indium::FunctionType::Fragment;
	info.bindings.push_back({ 0, 0, SIZE_MAX, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
	auto& sampler = info.bindings.emplace_back();
	sampler.type = Indium::BindingType::Sampler;
	sampler.internalIndex = 1;
	sampler.resourceArray = true;
	sampler.arrayLength = 2;
	std::string error;
	auto fragments = gpu.device->newLibrary(lod_sampler_array_spv, lod_sampler_array_spv_len, reflection, &error);
	if (!fragments) throw std::runtime_error(error);
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = vertices->newFunction("main");
	descriptor.fragmentFunction = fragments->newFunction("main");
	descriptor.colorAttachments.emplace_back().pixelFormat = Indium::PixelFormat::RGBA32Float;
	try {
		gpu.device->newRenderPipelineState(descriptor);
	} catch (const std::runtime_error& failure) {
		if (std::string(failure.what()).find("directly bound scalar sampler") == std::string::npos) throw;
		std::puts("PASS LOD query through a sampler array gives a named pipeline refusal");
		return;
	}
	throw std::runtime_error("LOD query through a sampler array was accepted");
}

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		auto library = gpu.library(lod_metallib, lod_metallib_len);
		using Type = Indium::TextureType;
		const Case cases[] {
			Case { "l_texture2d_float", Type::e2D, false, false },
			Case { "l_texture2d_array_float", Type::e2DArray, false, false },
			Case { "l_texture3d_float", Type::e3D, false, false },
			Case { "l_texturecube_float", Type::eCube, false, true },
			Case { "l_texturecube_array_float", Type::eCubeArray, false, true },
			Case { "l_depth2d_float", Type::e2D, true, false },
			Case { "l_depth2d_array_float", Type::e2DArray, true, false },
			Case { "l_depthcube_float", Type::eCube, true, true },
			Case { "l_depthcube_array_float", Type::eCubeArray, true, true },
			Case { "l_texture2d_half", Type::e2D, false, false },
		};
		Indium::LibraryReflection reflection;
		reflection.metalTextureLodQueries = true;
		for (const auto& test: cases) {
			auto& info = reflection.functions[test.entry];
			info.functionType = Indium::FunctionType::Fragment;
			info.stageInterface.push_back({ "uv", "float2", 0 });
			info.bindings.push_back({ 0, 0, SIZE_MAX, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
			info.bindings.push_back({ 0, 1, SIZE_MAX, Indium::BindingType::Sampler });
		}
		std::string error;
		auto source = gpu.device->newLibrary(lod_source_spv, lod_source_spv_len, reflection, &error);
		if (!source) throw std::runtime_error(error);
		std::puts("Precompiled Metal library");
		for (const auto& test: cases) check(gpu, library, test, false);
		std::puts("Metal source compiled by mslc");
		for (const auto& test: cases) check(gpu, source, test, true);

		// A library that needs separate modules must rewrite the selected entry as well.
		const auto& test = cases[0];
		size_t size = 0;
		Iridium::OutputInfo info;
		std::unique_ptr<void, decltype(&std::free)> module(
			Iridium::translateEntry(lod_metallib, lod_metallib_len, test.entry, size, info, &error), std::free);
		if (!module) throw std::runtime_error(error);
		const auto* words = static_cast<const uint32_t*>(module.get());
		std::unordered_map<std::string, std::vector<uint32_t>> entries;
		entries.emplace(test.entry, std::vector<uint32_t>(words, words + size / sizeof(uint32_t)));
		auto splitLibrary = std::make_shared<Indium::PrivateLibrary>(
			std::dynamic_pointer_cast<Indium::PrivateDevice>(gpu.device), reinterpret_cast<const char*>(words), size,
			Indium::functionInfosFromTranslation(info), std::move(entries), true);
		std::puts("Separate AIR entry module used by a mixed-stage library");
		check(gpu, splitLibrary, test, false, 1);
		checkSamplerArrayRefusal(gpu);
	});
}
