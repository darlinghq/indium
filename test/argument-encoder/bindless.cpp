// A kernel indexes an array of 16384 textures and one of 512 samplers in an argument buffer (bindless.metal, the
// example of the mslc docs), with an index that is not known at compile time. The app encodes only the few ids it
// uses, so the descriptor bindings are partially bound. Results are read back and compared with the value each
// texture was made to give.

#include "bindless_reflect_json.h"
#include "bindless_spv.h"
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

constexpr size_t textureCount = 16384;
constexpr size_t firstSampler = 16384;

// out = texel.r + first.g * 100, where first is texture 0; a NaN passes no comparison, so it is rejected first. The
// tolerance covers the fixed-point weights of linear filtering, which are 1/256 steps of a value up to 100
bool near(float value, float expected) {
	return !std::isnan(value) && std::fabs(value - expected) < 5e-3f;
}

}

int main() {
	Indium::init(nullptr, 0, false);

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

		auto reflection = MslcReflection::read(std::string(reinterpret_cast<const char*>(bindless_reflect_json), bindless_reflect_json_len));
		std::string error;
		auto library = device->newLibrary(bindless_spv, bindless_spv_len, reflection, &error);
		report(library != nullptr, "the bindless module loads, with 16384 textures and 512 samplers in its argument buffer");
		if (!library) {
			std::printf("newLibrary failed: %s\n", error.c_str());
		}
		auto function = library ? library->newFunction("pick") : nullptr;

		if (function) {
			const auto& argumentBuffers = function->argumentBuffers();
			report(argumentBuffers.size() == 1 && argumentBuffers[0].members.size() == 2
				&& argumentBuffers[0].members[0].arrayLength == 16384 && argumentBuffers[0].members[1].arrayLength == 512
				&& argumentBuffers[0].members[1].id == 16384,
				"the reflection has the arrays: ids 0 to 16383 for textures, 16384 to 16895 for samplers");

			auto encoder = function->newArgumentEncoder(0);
			report(encoder && encoder->encodedLength() == (16384 + 512) * 8, "the argument buffer takes 8 bytes for each of the 16896 ids");

			auto pipeline = device->newComputePipelineState(function);
			auto queue = device->newCommandQueue();

			// 2x1 textures: sampling at x = 0.5 gives the right texel with a nearest sampler and the mean of both with a linear one
			auto makeTexture = [&](uint8_t left, uint8_t right, uint8_t g) {
				Indium::TextureDescriptor descriptor;
				descriptor.pixelFormat = Indium::PixelFormat::RGBA8Unorm;
				descriptor.width = 2;
				descriptor.usage = Indium::TextureUsage::ShaderRead;
				auto texture = device->newTexture(descriptor);
				uint8_t texels[8] = { left, g, 0, 255, right, g, 0, 255 };
				texture->replaceRegion(Indium::Region::make2D(0, 0, 2, 1), 0, texels, 8);
				return texture;
			};
			auto texture0 = makeTexture(51, 102, 102);   // left 0.2, right 0.4, g 0.4
			auto texture5 = makeTexture(153, 204, 0);    // left 0.6, right 0.8
			auto textureLast = makeTexture(255, 0, 0);   // left 1.0, right 0.0
			auto texture5Again = makeTexture(0, 255, 0); // left 0.0, right 1.0
			Indium::SamplerDescriptor nearestDescriptor;
			Indium::SamplerDescriptor linearDescriptor;
			linearDescriptor.minFilter = Indium::SamplerMinMagFilter::Linear;
			linearDescriptor.magFilter = Indium::SamplerMinMagFilter::Linear;
			auto nearest = device->newSamplerState(nearestDescriptor);
			auto linear = device->newSamplerState(linearDescriptor);

			auto argumentBuffer = device->newBuffer(encoder->encodedLength(), Indium::ResourceOptions::StorageModeShared);
			encoder->setArgumentBuffer(argumentBuffer, 0);
			encoder->setTexture(texture0, 0);
			encoder->setTexture(texture5, 5);
			encoder->setTexture(textureLast, textureCount - 1);
			encoder->setSamplerStates({ nearest, linear }, { firstSampler, 2 });

			// one threadgroup of eight threads, with the indices in an order the lanes cannot guess: the index is not
			// uniform across the group, so the shader's NonUniform decorations are what make this right
			constexpr size_t lanes = 8;
			constexpr uint32_t unencoded = 7;
			uint32_t pickValues[lanes] = { textureCount - 1, 0, 5, 5, 0, textureCount - 1, unencoded, 0 };
			auto out = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			auto picks = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			std::memcpy(picks->contents(), pickValues, sizeof(pickValues));

			auto dispatch = [&](const std::shared_ptr<Indium::Buffer>& arguments, size_t argumentsOffset) {
				std::fill_n(static_cast<float*>(out->contents()), 16, -1234.5f);
				auto commandBuffer = queue->commandBuffer();
				auto compute = commandBuffer->computeCommandEncoder();
				compute->setComputePipelineState(pipeline);
				compute->setBuffer(arguments, argumentsOffset, 0);
				compute->setBuffer(out, 0, 1);
				compute->setBuffer(picks, 0, 2);
				compute->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { lanes, 1, 1 });
				compute->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
			};

			// what each pick gives: sampler (index & 1) of the two, so 0 is the nearest and 5 and 16383 the linear one; the
			// kernel adds the g of texture 0 times 100, 40
			const float expectedByIndex[3] = { 40.4f, 40.7f, 40.5f };
			auto expected = [&](uint32_t pick) {
				return pick == 0 ? expectedByIndex[0] : pick == 5 ? expectedByIndex[1] : pick == textureCount - 1 ? expectedByIndex[2] : 40.0f;
			};
			auto allMatch = [&](const float* result, const std::vector<float>& wanted) {
				for (size_t lane = 0; lane < lanes; ++lane) {
					if (!near(result[lane], wanted[lane])) {
						return false;
					}
				}
				return true;
			};
			std::vector<float> wanted;
			for (auto pick: pickValues) {
				wanted.push_back(expected(pick));
			}

			dispatch(argumentBuffer, 0);
			auto result = static_cast<const float*>(out->contents());
			report(allMatch(result, wanted),
				"eight lanes of one group, each with its own dynamic index, read their own texture through their own sampler (nearest and linear)");
			report(!near(result[2], expectedByIndex[0]) && !near(result[0], expectedByIndex[1]),
				"negative control: the comparison tells one texture and one sampler from another");
			report(near(result[6], 40.0f), "an element nothing was encoded at reads as an empty texture, with the fallback sampler, and does not fault");

			// another texture at an id: the next dispatch writes the descriptor again
			encoder->setTexture(texture5Again, 5);
			dispatch(argumentBuffer, 0);
			wanted[2] = wanted[3] = 40.5f;
			wanted[6] = 40.0f;
			report(allMatch(result, wanted), "a texture encoded after a dispatch is used by the next one");

			// a copy of the bytes of an encoded argument buffer is legal Metal, and carries the resource IDs with it. Here the
			// memory is never read, so it has no encoded resources: every element reads as empty (the kernel's result is 0, not a fault)
			auto copied = device->newBuffer(1024, Indium::ResourceOptions::StorageModeShared);
			std::memcpy(static_cast<char*>(copied->contents()) + 512, argumentBuffer->contents(), encoder->encodedLength());
			dispatch(copied, 512);
			bool allEmpty = true;
			for (size_t lane = 0; lane < lanes; ++lane) {
				allEmpty = allEmpty && near(result[lane], 0.0f);
			}
			report(allEmpty, "an argument buffer whose bytes were copied has no encoded resources: its elements read as empty and do not fault");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
