// Copyright (C) 2026 Lubos Dolezel
//
// The per-draw texture flags (FunctionReflection::textureFlags): a compute function, compiled by mslc from
// texture-flags.metal, tests a texture for null with is_null_texture and writes a colour texture. The test
// dispatches it with a texture bound and with none, writing an sRGB texture (made as the UNORM image it can be
// stored through) and a UNORM one, and reads the results back:
//  - is_null_texture is 0 with a texture bound and 1 with none, for the same pipeline state;
//  - the sRGB texture holds the encoded colour, the UNORM one the colour as written.
// Needs a Vulkan device. The fixtures are produced as README.md says.
#include "texture-flags-spv.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
	unsigned failures = 0;

	void check(bool condition, const char* what) {
		std::printf("%s: %s\n", condition ? "PASS" : "FAIL", what);
		if (!condition) {
			++failures;
		}
	}

	// the sRGB transfer function, from the standard (IEC 61966-2-1)
	int encodeSrgb(float linear) {
		float encoded = linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
		return static_cast<int>(std::lround(encoded * 255.0f));
	}
}

int main() {
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	if (!device) return 2;
	std::atomic<bool> running { true };
	std::thread polling([&] { while (running) device->pollEvents(UINT64_MAX); });
	try {
		Indium::LibraryReflection reflection;
		auto& function = reflection.functions["flags"];
		function.functionType = Indium::FunctionType::Kernel;
		// as mslc reports them (texture-flags.reflect.json)
		function.bindings.push_back({ 0, 0, SIZE_MAX, Indium::BindingType::Buffer, Indium::TextureAccessType::Sample });
		function.bindings.push_back({ 0, 1, SIZE_MAX, Indium::BindingType::Texture, Indium::TextureAccessType::Sample });
		function.bindings.push_back({ 1, 2, SIZE_MAX, Indium::BindingType::Texture, Indium::TextureAccessType::Write });
		function.textureFlags = Indium::FunctionReflection::TextureFlags { 0, 32, 0, 16 };

		std::string error;
		auto library = device->newLibrary(texture_flags_spv, texture_flags_spv_len, reflection, &error);
		if (!library) {
			std::fprintf(stderr, "FAIL newLibrary: %s\n", error.c_str());
			return 1;
		}
		auto pipeline = device->newComputePipelineState(library->newFunction("flags"));
		auto queue = device->newCommandQueue();
		auto result = device->newBuffer(sizeof(uint32_t), Indium::ResourceOptions::StorageModeShared);

		auto makeTexture = [&](Indium::PixelFormat format) {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, 4, 4, false);
			descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
			descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
			return device->newTexture(descriptor);
		};
		auto bound = makeTexture(Indium::PixelFormat::RGBA8Unorm);
		auto srgb = makeTexture(Indium::PixelFormat::RGBA8Unorm_sRGB);
		auto unorm = makeTexture(Indium::PixelFormat::RGBA8Unorm);
		check(bound && srgb && unorm, "an sRGB texture that shaders write is made, next to a UNORM one");

		auto dispatch = [&](std::shared_ptr<Indium::Texture> input, std::shared_ptr<Indium::Texture> output) {
			*static_cast<uint32_t*>(result->contents()) = 0xdeadbeef;
			auto commands = queue->commandBuffer();
			auto encoder = commands->computeCommandEncoder();
			encoder->setComputePipelineState(pipeline);
			encoder->setBuffer(result, 0, 0);
			encoder->setTexture(input, 0);
			encoder->setTexture(output, 1);
			encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
			encoder->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
			return *static_cast<uint32_t*>(result->contents());
		};
		auto texel = [&](std::shared_ptr<Indium::Texture> texture, unsigned char out[4]) {
			texture->getBytes(Indium::Region { 0, 0, 0, 1, 1, 1 }, 0, out, 4);
		};

		unsigned char srgbTexel[4] = {}, unormTexel[4] = {};
		check(dispatch(bound, srgb) == 0, "is_null_texture is false with a texture bound");
		texel(srgb, srgbTexel);
		check(dispatch(nullptr, unorm) == 1, "is_null_texture is true with none bound, under the same pipeline state");
		texel(unorm, unormTexel);
		check(dispatch(bound, unorm) == 0, "is_null_texture is false again once a texture is bound");

		// 0.5, 0.25, 0.1 and alpha 0.75: alpha is never encoded
		const float colour[3] = { 0.5f, 0.25f, 0.1f };
		bool encodedOk = true, plainOk = true;
		for (int channel = 0; channel < 3; ++channel) {
			encodedOk = encodedOk && std::abs(srgbTexel[channel] - encodeSrgb(colour[channel])) <= 1;
			plainOk = plainOk && std::abs(unormTexel[channel] - static_cast<int>(std::lround(colour[channel] * 255.0f))) <= 1;
		}
		check(encodedOk && std::abs(srgbTexel[3] - 191) <= 1, "the sRGB texture holds the encoded colour and the plain alpha");
		check(plainOk && std::abs(unormTexel[3] - 191) <= 1, "the UNORM texture holds the colour as written");
		check(srgbTexel[0] > unormTexel[0] + 20, "negative control: the encoded red differs from the plain one");
	} catch (const std::exception& error) {
		std::fprintf(stderr, "FAIL exception: %s\n", error.what());
		++failures;
	}
	running = false; device->wakeupEventLoop(); polling.join(); device.reset();
	Indium::finit();
	std::printf("RESULT failures=%u\n", failures);
	return failures ? 1 : 0;
}
