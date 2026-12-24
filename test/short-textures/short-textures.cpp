// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of short-textures.metallib (see shadersrc/short-textures.ll) on 4x4 RGBA16Uint and RGBA16Sint
// textures. ushort and short textures are bound with 32-bit integer sampled types, so each read, sample and write
// converts between 16 and 32 bits: the test checks that reads keep the low 16 bits, that writes zero-extend ushort
// texels and sign-extend short ones, and that the kernel's 16-bit arithmetic wraps as it does on the CPU.
// Prints SKIP and exits 0 without a Vulkan device.

#include "short-textures.h"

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

constexpr size_t size = 4;
constexpr size_t count = size * size * 4;

// texel values spread over the whole 16-bit range, including 0xffff (which + 1 wraps to 0) and, for short,
// -32768 (which - 1 wraps to 32767)
uint16_t unsignedValue(size_t i) {
	return static_cast<uint16_t>(i * 0x1111 / 4 + (i % 4));
}

int16_t signedValue(size_t i) {
	return static_cast<int16_t>(static_cast<uint16_t>(0x8000 + i * 0x1111 / 4 - (i % 4) * 0x2000));
}

std::shared_ptr<Indium::Texture> makeTexture(std::shared_ptr<Indium::Device> device, Indium::PixelFormat format, Indium::TextureUsage usage, const void* data) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = Indium::TextureType::e2D;
	descriptor.pixelFormat = format;
	descriptor.width = size;
	descriptor.height = size;
	descriptor.usage = usage;
	auto texture = device->newTexture(descriptor);
	texture->replaceRegion(Indium::Region::make2D(0, 0, size, size), 0, data, size * 8);
	return texture;
}

template<typename T>
bool check(std::shared_ptr<Indium::Texture> texture, const std::vector<T>& want, const char* what) {
	std::vector<T> got(count);
	texture->getBytes(Indium::Region::make2D(0, 0, size, size), 0, got.data(), size * 8);
	for (size_t i = 0; i < count; ++i) {
		if (got[i] != want[i]) {
			std::printf("  %s, component %zu: got %d, expected %d\n", what, i, static_cast<int>(got[i]), static_cast<int>(want[i]));
			return false;
		}
	}
	return true;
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
		auto library = device->newLibrary(short_textures_metallib, short_textures_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("convert16"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<uint16_t> unsignedTexels(count), zeros(count, 0);
				std::vector<int16_t> signedTexels(count);
				for (size_t i = 0; i < count; ++i) {
					unsignedTexels[i] = unsignedValue(i);
					signedTexels[i] = signedValue(i);
				}
				auto read = Indium::TextureUsage::ShaderRead;
				auto write = Indium::TextureUsage::ShaderWrite;
				auto readWrite = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
				auto u = makeTexture(device, Indium::PixelFormat::RGBA16Uint, read, unsignedTexels.data());
				auto s = makeTexture(device, Indium::PixelFormat::RGBA16Sint, read, signedTexels.data());
				auto rw = makeTexture(device, Indium::PixelFormat::RGBA16Uint, readWrite, unsignedTexels.data());
				auto uo = makeTexture(device, Indium::PixelFormat::RGBA16Uint, write, zeros.data());
				auto so = makeTexture(device, Indium::PixelFormat::RGBA16Sint, write, zeros.data());
				// the default sampler filters by the nearest texel, as integer textures need
				auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setTexture(u, 0);
				encoder->setTexture(s, 1);
				encoder->setTexture(rw, 2);
				encoder->setTexture(uo, 3);
				encoder->setTexture(so, 4);
				encoder->setSamplerState(sampler, 0);
				encoder->dispatchThreads(Indium::Size { size, size, 1 }, Indium::Size { size, size, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<uint16_t> wantUnsigned(count), wantFlipped(count);
				std::vector<int16_t> wantSigned(count);
				for (size_t i = 0; i < count; ++i) {
					wantUnsigned[i] = static_cast<uint16_t>(unsignedTexels[i] + 1);
					wantSigned[i] = static_cast<int16_t>(static_cast<uint16_t>(signedTexels[i]) - 1);
					wantFlipped[i] = static_cast<uint16_t>(unsignedTexels[i] ^ 0x8000);
				}
				report(check(uo, wantUnsigned, "ushort read + 1"), "a ushort texture read and written by a kernel keeps 16-bit values");
				report(check(so, wantSigned, "short sample - 1"), "a short texture sampled and written by a kernel keeps signed 16-bit values");
				report(check(rw, wantFlipped, "ushort read_write ^ 0x8000"), "a read_write ushort texture keeps values with the top bit set");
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
