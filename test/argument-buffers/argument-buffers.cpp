// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of argument-buffers.metallib (see shadersrc/argument-buffers.ll), which reads every kind of member
// from an argument buffer: constants, device pointers, a nested structure, a texture and a sampler, an array of
// textures indexed per thread, a nil texture, and a pointer to a second argument buffer with a texture it writes.
// The argument buffers are filled by hand, as the Metal documentation describes for a Tier 2 device: a pointer
// member holds the buffer's gpuAddress plus an offset, a texture or sampler member its gpuResourceID. The textures
// are declared with useResource. Prints SKIP and exits 0 without a Vulkan device.

#include "argument-buffers.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cmath>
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

constexpr uint32_t threads = 6;

template<typename T>
void put(std::vector<uint8_t>& bytes, size_t offset, T value) {
	std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::shared_ptr<Indium::Texture> solidTexture(const std::shared_ptr<Indium::Device>& device, float r, float g, Indium::TextureUsage usage, size_t width = 1) {
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, width, 1, false);
	descriptor.usage = usage;
	auto texture = device->newTexture(descriptor);
	std::vector<float> texels;
	for (size_t i = 0; i < width; ++i) {
		texels.insert(texels.end(), { r, g, 0.0f, 1.0f });
	}
	texture->replaceRegion(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { width, 1, 1 } }, 0, 0, texels.data(), width * 16, 0);
	return texture;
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
		auto library = device->newLibrary(argument_buffers_metallib, argument_buffers_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("argument_buffers"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}

				std::vector<float> dataValues(threads);
				for (uint32_t t = 0; t < threads; ++t) {
					dataValues[t] = float(t + 1);
				}
				// the data pointer points 16 bytes into its buffer, which holds four other floats in front
				std::vector<float> dataStorage(4, -1.0f);
				dataStorage.insert(dataStorage.end(), dataValues.begin(), dataValues.end());
				auto data = device->newBuffer(dataStorage.data(), dataStorage.size() * 4, Indium::ResourceOptions::StorageModeShared);
				const float pValue = 0.25f;
				auto p = device->newBuffer(&pValue, 4, Indium::ResourceOptions::StorageModeShared);

				auto sampled = solidTexture(device, 7.0f, 8.0f, Indium::TextureUsage::ShaderRead);
				std::shared_ptr<Indium::Texture> elements[3] = {
					solidTexture(device, 0.0f, 10.0f, Indium::TextureUsage::ShaderRead),
					solidTexture(device, 0.0f, 20.0f, Indium::TextureUsage::ShaderRead),
					solidTexture(device, 0.0f, 30.0f, Indium::TextureUsage::ShaderRead),
				};
				auto written = solidTexture(device, -1.0f, -1.0f, Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite, threads);
				Indium::SamplerDescriptor samplerDescriptor {};
				auto sampler = device->newSamplerState(samplerDescriptor);

				// the nested argument buffer: one texture
				std::vector<uint8_t> nestedBytes(8, 0);
				put<uint64_t>(nestedBytes, 0, Indium::textureResourceID(written));
				auto nested = device->newBuffer(nestedBytes.data(), nestedBytes.size(), Indium::ResourceOptions::StorageModeShared);

				const float scale = 3.0f;
				const float k = 0.5f;
				const uint32_t count = 42;
				std::vector<uint8_t> argBytes(96, 0);
				put<float>(argBytes, 0, scale);
				put<uint64_t>(argBytes, 8, data->gpuAddress() + 16);
				put<uint64_t>(argBytes, 16, Indium::textureResourceID(sampled));
				put<uint64_t>(argBytes, 24, Indium::samplerResourceID(sampler));
				put<float>(argBytes, 32, k);
				put<uint64_t>(argBytes, 40, p->gpuAddress());
				for (size_t i = 0; i < 3; ++i) {
					put<uint64_t>(argBytes, 48 + 8 * i, Indium::textureResourceID(elements[i]));
				}
				put<uint32_t>(argBytes, 72, count);
				put<uint64_t>(argBytes, 80, nested->gpuAddress());
				// offset 88 stays 0: a nil texture
				auto args = device->newBuffer(argBytes.data(), argBytes.size(), Indium::ResourceOptions::StorageModeShared);

				std::vector<uint32_t> unset(threads * 4, 0xeeeeeeee);
				auto out = device->newBuffer(unset.data(), unset.size() * 4, Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(args, 0, 0);
				encoder->setBuffer(out, 0, 1);
				for (const auto& buffer: { data, p, nested }) {
					encoder->useResource(buffer, Indium::ResourceUsage::Read);
				}
				for (const auto& texture: { sampled, elements[0], elements[1], elements[2] }) {
					encoder->useResource(texture, Indium::ResourceUsage::Read);
				}
				encoder->useResource(written, Indium::ResourceUsage::Write);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<float> words(threads * 4);
				std::memcpy(words.data(), out->contents(), words.size() * 4);
				for (uint32_t t = 0; t < threads; ++t) {
					auto at = [&](uint32_t k) { return words[t * 4 + k]; };
					std::string thread = "thread " + std::to_string(t) + ": ";
					float expected0 = dataValues[t] * scale + k + pValue;
					report(std::fabs(at(0) - expected0) < 1e-5f, thread + "constants and pointers give " + std::to_string(at(0)) + ", expected " + std::to_string(expected0));
					report(at(1) == 7.0f, thread + "the texture sampled with the sampler gives " + std::to_string(at(1)) + ", expected 7");
					float expected2 = 10.0f * float(t % 3 + 1);
					report(at(2) == expected2, thread + "texture " + std::to_string(t % 3) + " of the array gives " + std::to_string(at(2)) + ", expected " + std::to_string(expected2));
					report(at(3) == float(count) + 1000.0f, thread + "the constant and the nil checks give " + std::to_string(at(3)) + ", expected 1042");
				}

				std::vector<float> texels(threads * 4);
				written->getBytes(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { threads, 1, 1 } }, 0, texels.data(), threads * 16);
				bool writes = true;
				for (uint32_t t = 0; t < threads; ++t) {
					writes = writes && texels[t * 4] == float(t) && texels[t * 4 + 1] == 2.0f * float(t) && texels[t * 4 + 3] == 1.0f;
				}
				report(writes, "the texture of the nested argument buffer is written");
			} catch (const std::exception& e) {
				report(false, std::string("exception: ") + e.what());
			}
		}

		keepPollingDevice = false;
		devicePollingThread.join();
	}

	Indium::finit();
	return failures == 0 ? 0 : 1;
}
