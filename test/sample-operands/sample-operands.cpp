// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of sample-operands.metallib (see shadersrc/sample-operands.ll) in one thread and checks that samples
// of depth textures in the form the compiler emits, with offsets only known at run time or constant ones, comparing
// samples and a sample with gradients read the texels the Metal Shading Language specification says they do. Prints
// SKIP and exits 0 without a Vulkan device.

#include "sample-operands.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

float depthTexel(uint32_t x, uint32_t y) {
	return float(y * 4 + x + 1) / 32.0f;
}

float layerTexel(uint32_t layer, uint32_t x, uint32_t y) {
	return float(layer * 16 + y * 4 + x + 1) / 64.0f;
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
		std::printf("device: %s\n", device->name().c_str());
		// the bounded wait lets the thread see the flag even if the wakeup comes before it waits
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(100000000);
			}
		});
		auto queue = device->newCommandQueue();
		auto library = device->newLibrary(sample_operands_metallib, sample_operands_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("sample_operands"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}

				auto depth = device->newTexture(Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 4, 4, false));
				std::vector<float> depthTexels;
				for (uint32_t y = 0; y < 4; ++y) {
					for (uint32_t x = 0; x < 4; ++x) {
						depthTexels.push_back(depthTexel(x, y));
					}
				}
				depth->replaceRegion(Indium::Region::make2D(0, 0, 4, 4), 0, depthTexels.data(), 4 * sizeof(float));

				auto layersDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 4, 4, false);
				layersDescriptor.textureType = Indium::TextureType::e2DArray;
				layersDescriptor.arrayLength = 2;
				auto layers = device->newTexture(layersDescriptor);
				for (uint32_t layer = 0; layer < 2; ++layer) {
					std::vector<float> texels;
					for (uint32_t y = 0; y < 4; ++y) {
						for (uint32_t x = 0; x < 4; ++x) {
							texels.push_back(layerTexel(layer, x, y));
						}
					}
					layers->replaceRegion(Indium::Region::make2D(0, 0, 4, 4), 0, layer, texels.data(), 4 * sizeof(float), 16 * sizeof(float));
				}

				auto color = device->newTexture(Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, 4, 4, false));
				std::vector<float> colorTexels;
				for (uint32_t y = 0; y < 4; ++y) {
					for (uint32_t x = 0; x < 4; ++x) {
						colorTexels.insert(colorTexels.end(), { float(x), float(y), 0.0f, 1.0f });
					}
				}
				color->replaceRegion(Indium::Region::make2D(0, 0, 4, 4), 0, colorTexels.data(), 16 * sizeof(float));

				Indium::SamplerDescriptor nearest {};
				auto sampler = device->newSamplerState(nearest);
				Indium::SamplerDescriptor comparing {};
				comparing.compareFunction = Indium::CompareFunction::Less;
				auto compareSampler = device->newSamplerState(comparing);

				int32_t params[3] = { 1, -1, 0 };
				float level = 0;
				std::memcpy(&params[2], &level, 4);
				std::vector<float> unset(9, -1.0f);
				auto paramBuffer = device->newBuffer(params, sizeof(params), Indium::ResourceOptions::StorageModeShared);
				auto outBuffer = device->newBuffer(unset.data(), unset.size() * 4, Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(paramBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->setTexture(depth, 0);
				encoder->setTexture(layers, 1);
				encoder->setTexture(color, 2);
				encoder->setSamplerState(sampler, 0);
				encoder->setSamplerState(compareSampler, 1);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<float> out(unset.size());
				std::memcpy(out.data(), outBuffer->contents(), out.size() * 4);
				for (float value: out) {
					std::printf(" %g", value);
				}
				std::printf("\n");
				report(out[0] == depthTexel(2, 0), "a depth sample with an offset only known at run time and an explicit level");
				report(out[1] == depthTexel(1, 2), "a depth sample with a constant offset");
				report(out[2] == layerTexel(1, 2, 0), "a depth array sample of layer 1 with an offset only known at run time");
				report(out[3] == 1.0f && out[4] == 0.0f, "a comparing sample takes the reference value after the coordinates");
				report(out[5] == 2.0f && out[6] == 1.0f && out[7] == 0.0f && out[8] == 1.0f, "a sample with gradients and a constant offset");
			} catch (const std::exception& e) {
				report(false, e.what());
			}
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
