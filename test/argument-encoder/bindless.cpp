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

// out = texel.r + first.g * 100, where first is texture 0; a NaN passes no comparison, so it is rejected first
bool near(float value, float expected) {
	return !std::isnan(value) && std::fabs(value - expected) < 1e-4f;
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

			auto makeTexture = [&](uint8_t r, uint8_t g) {
				Indium::TextureDescriptor descriptor;
				descriptor.pixelFormat = Indium::PixelFormat::RGBA8Unorm;
				descriptor.usage = Indium::TextureUsage::ShaderRead;
				auto texture = device->newTexture(descriptor);
				uint8_t texel[4] = { r, g, 0, 255 };
				texture->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, texel, 4);
				return texture;
			};
			auto texture0 = makeTexture(51, 102);      // r 0.2, g 0.4
			auto texture5 = makeTexture(153, 0);       // r 0.6
			auto textureLast = makeTexture(255, 0);    // r 1.0
			auto texture5Again = makeTexture(204, 0);  // r 0.8
			auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});

			auto argumentBuffer = device->newBuffer(encoder->encodedLength(), Indium::ResourceOptions::StorageModeShared);
			encoder->setArgumentBuffer(argumentBuffer, 0);
			encoder->setTexture(texture0, 0);
			encoder->setTexture(texture5, 5);
			encoder->setTexture(textureLast, textureCount - 1);
			encoder->setSamplerStates({ sampler, sampler }, { firstSampler, 2 });

			auto out = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			auto picks = device->newBuffer(64, Indium::ResourceOptions::StorageModeShared);
			uint32_t pickValues[3] = { 0, 5, textureCount - 1 };
			std::memcpy(picks->contents(), pickValues, sizeof(pickValues));

			auto dispatch = [&]() {
				std::fill_n(static_cast<float*>(out->contents()), 16, -1234.5f);
				auto commandBuffer = queue->commandBuffer();
				auto compute = commandBuffer->computeCommandEncoder();
				compute->setComputePipelineState(pipeline);
				compute->setBuffer(argumentBuffer, 0, 0);
				compute->setBuffer(out, 0, 1);
				compute->setBuffer(picks, 0, 2);
				compute->dispatchThreadgroups(Indium::Size { 3, 1, 1 }, Indium::Size { 1, 1, 1 });
				compute->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
			};

			dispatch();
			auto result = static_cast<const float*>(out->contents());
			report(near(result[0], 0.2f + 40.0f) && near(result[1], 0.6f + 40.0f) && near(result[2], 1.0f + 40.0f),
				"a texture picked by a dynamic index is the one encoded at that id, first and last of the array too");
			report(!near(result[1], 0.2f + 40.0f), "negative control: the comparison tells one texture from another");

			// another texture at an id: the next dispatch writes the descriptor again
			encoder->setTexture(texture5Again, 5);
			dispatch();
			report(near(result[1], 0.8f + 40.0f) && near(result[0], 0.2f + 40.0f), "a texture encoded after a dispatch is used by the next one");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
