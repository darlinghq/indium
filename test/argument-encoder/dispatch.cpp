// A kernel with an argument buffer (args.metal) reads the texture and sampler and the pointers an ArgumentEncoder
// encoded, once the buffer is bound with setBuffer() at its index. The results are read back and compared with a
// host computation of the same texture reads.

#include "args_reflect_json.h"
#include "args_spv.h"
#include "mslc-reflection.hpp"

#include <indium/indium.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

constexpr size_t width = 4;
constexpr float poison = -1234.5f;

// out[i] = texel(i).r * scale[0] + texel(i).g * scale[1]; the sampler is nearest, so the texel is the one at x = i
bool matches(const float* result, const uint8_t* texels, float scale0, float scale1) {
	for (size_t i = 0; i < width; ++i) {
		float expected = (texels[i * 4] / 255.0f) * scale0 + (texels[i * 4 + 1] / 255.0f) * scale1;
		// a NaN compares false with everything, so it has to be rejected by itself
		if (std::isnan(result[i]) || std::fabs(result[i] - expected) > 1e-5f) {
			return false;
		}
	}
	return true;
}

}

int main() {
	Indium::init(nullptr, 0, !!getenv("INDIUM_TEST_VALIDATION"));

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		bool keepPolling = true;
		std::thread pollingThread([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto reflection = MslcReflection::read(std::string(reinterpret_cast<const char*>(args_reflect_json), args_reflect_json_len));
		std::string error;
		auto library = device->newLibrary(args_spv, args_spv_len, reflection, &error);
		auto function = library ? library->newFunction("sampleThrough") : nullptr;
		report(function != nullptr, "the mslc library loads");

		if (function) {
			auto pipeline = device->newComputePipelineState(function);
			auto queue = device->newCommandQueue();

			auto makeTexture = [&](const uint8_t* texels) {
				Indium::TextureDescriptor descriptor;
				descriptor.pixelFormat = Indium::PixelFormat::RGBA8Unorm;
				descriptor.width = width;
				descriptor.height = 1;
				descriptor.usage = Indium::TextureUsage::ShaderRead;
				auto texture = device->newTexture(descriptor);
				texture->replaceRegion(Indium::Region::make2D(0, 0, width, 1), 0, texels, width * 4);
				return texture;
			};
			auto makeFloats = [&](float a, float b) {
				auto buffer = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
				auto contents = static_cast<float*>(buffer->contents());
				std::memset(contents, 0, 64);
				contents[0] = a;
				contents[1] = b;
				return buffer;
			};

			uint8_t texelsA[width * 4] = { 255, 0, 0, 255,  0, 255, 0, 255,  51, 102, 153, 255,  204, 51, 0, 255 };
			uint8_t texelsB[width * 4] = { 0, 255, 0, 255,  255, 255, 0, 255,  10, 20, 30, 255,  0, 0, 0, 255 };
			auto textureA = makeTexture(texelsA);
			auto textureB = makeTexture(texelsB);
			auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});
			auto scaleA = makeFloats(2.0f, 3.0f);
			auto scaleB = makeFloats(0.5f, 10.0f);
			auto outA = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			auto outB = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			std::fill_n(static_cast<float*>(outA->contents()), 16, poison);
			std::fill_n(static_cast<float*>(outB->contents()), 16, poison);

			// two argument buffers of one buffer, at offsets 0 and 64, with different resources
			auto argumentBuffer = device->newBuffer(256, Indium::ResourceOptions::StorageModeShared);
			auto encoder = function->newArgumentEncoder(0);
			encoder->setArgumentBuffer(argumentBuffer, 0);
			encoder->setTexture(textureA, 0);
			encoder->setSamplerState(sampler, 1);
			encoder->setBuffer(outA, 0, 2);
			encoder->setBuffer(scaleA, 0, 3);
			encoder->setArgumentBuffer(argumentBuffer, 64);
			encoder->setTexture(textureB, 0);
			encoder->setSamplerState(sampler, 1);
			encoder->setBuffer(outB, 0, 2);
			encoder->setBuffer(scaleB, 0, 3);

			uint32_t widthValue = width;
			auto dispatch = [&](size_t argumentBufferOffset) {
				auto commandBuffer = queue->commandBuffer();
				auto compute = commandBuffer->computeCommandEncoder();
				compute->setComputePipelineState(pipeline);
				compute->setBuffer(argumentBuffer, argumentBufferOffset, 0);
				compute->setBytes(&widthValue, sizeof(widthValue), 1);
				compute->dispatchThreadgroups(Indium::Size { width, 1, 1 }, Indium::Size { 1, 1, 1 });
				compute->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
			};

			dispatch(0);
			auto resultA = static_cast<const float*>(outA->contents());
			report(matches(resultA, texelsA, 2.0f, 3.0f), "the argument buffer at offset 0 binds its texture, sampler and pointers");
			report(resultA[0] == 2.0f, "the first texel (red) times the first scale is exact");
			report(std::isnan(poison) == false && static_cast<const float*>(outB->contents())[0] == poison,
				"the second argument buffer's output is untouched by the first dispatch");

			dispatch(64);
			auto resultB = static_cast<const float*>(outB->contents());
			report(matches(resultB, texelsB, 0.5f, 10.0f), "the argument buffer at offset 64 binds its own resources");

			// negative controls: the comparison fires on a wrong table, and the first table did not change
			report(!matches(resultB, texelsA, 2.0f, 3.0f), "negative control: the second dispatch does not match the first's inputs");
			report(matches(resultA, texelsA, 2.0f, 3.0f), "the first dispatch's output was not overwritten by the second");

			// change what the argument buffer holds after the first dispatch, and dispatch again: the encoder is
			// read when the buffer is bound, so the new resources are used
			encoder->setArgumentBuffer(argumentBuffer, 0);
			encoder->setTexture(textureB, 0);
			encoder->setBuffer(scaleB, 0, 3);
			dispatch(0);
			report(matches(resultA, texelsB, 0.5f, 10.0f), "resources encoded after an earlier dispatch are used by the next one");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
