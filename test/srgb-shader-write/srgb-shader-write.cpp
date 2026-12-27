// Copyright (C) 2026 Lubos Dolezel
//
// Shader writes to textures of an sRGB pixel format, from functions translated from AIR: the stored bytes are the
// encoded values. See README.md.

#include "srgb-shader-write.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Indium::PixelFormat;
using Indium::TextureUsage;

constexpr size_t size = 16;
constexpr float color[4] = { 0.25f, 0.6f, 0.002f, 0.4f };
constexpr auto readWrite = TextureUsage::ShaderRead | TextureUsage::ShaderWrite;

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

float encoded(float linear) {
	return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1 / 2.4f) - 0.055f;
}

struct Context {
	std::shared_ptr<Indium::Device> device;
	std::shared_ptr<Indium::CommandQueue> queue;
	std::shared_ptr<Indium::Library> library;

	std::shared_ptr<Indium::Texture> texture(PixelFormat format, bool mipmapped, TextureUsage usage) {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, size, size, mipmapped);
		descriptor.usage = usage;
		return device->newTexture(descriptor);
	}

	std::shared_ptr<Indium::Buffer> buffer(const void* bytes, size_t length) {
		auto result = device->newBuffer(length, Indium::ResourceOptions::StorageModeShared);
		std::memcpy(result->contents(), bytes, length);
		return result;
	}

	void dispatch(const char* kernel, size_t extent, const std::function<void(Indium::ComputeCommandEncoder&)>& bind) {
		auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
		if (!pipeline) {
			throw std::runtime_error(std::string("no pipeline for ") + kernel);
		}
		auto commandBuffer = queue->commandBuffer();
		auto encoder = commandBuffer->computeCommandEncoder();
		encoder->setComputePipelineState(pipeline);
		bind(*encoder);
		encoder->dispatchThreadgroups(Indium::Size { extent, extent, 1 }, Indium::Size { 1, 1, 1 });
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();
	}

	// every texel of `level` holds the colour, encoded or as it is, within one step
	void check(const std::shared_ptr<Indium::Texture>& texture, size_t level, bool srgb, bool bgra, const std::string& what) {
		const size_t extent = size >> level;
		std::vector<uint8_t> bytes(extent * extent * 4);
		texture->getBytes(Indium::Region::make2D(0, 0, extent, extent), level, bytes.data(), extent * 4);
		for (size_t i = 0; i < bytes.size(); ++i) {
			const size_t stored = i % 4;
			const size_t channel = bgra && stored < 3 ? 2 - stored : stored;
			const float want = 255 * (srgb && channel < 3 ? encoded(color[channel]) : color[channel]);
			if (std::fabs(bytes[i] - want) > 1.01f) {
				std::printf("  texel %zu channel %zu: %u, expected %.1f\n", i / 4, channel, bytes[i], want);
				report(false, what);
				return;
			}
		}
		report(true, what);
	}
};

void run(Context& context) {
	auto colorBuffer = context.buffer(color, sizeof(color));
	auto fill = [&](const char* kernel, const std::shared_ptr<Indium::Texture>& texture, size_t index, size_t extent) {
		context.dispatch(kernel, extent, [&](auto& encoder) {
			encoder.setBuffer(colorBuffer, 0, 0);
			encoder.setTexture(texture, index);
		});
	};

	const struct { PixelFormat format; bool srgb; bool bgra; const char* name; } formats[] = {
		{ PixelFormat::RGBA8Unorm_sRGB, true, false, "RGBA8Unorm_sRGB" },
		{ PixelFormat::BGRA8Unorm_sRGB, true, true, "BGRA8Unorm_sRGB" },
		{ PixelFormat::RGBA8Unorm, false, false, "RGBA8Unorm" },
	};
	for (const auto& format: formats) {
		auto texture = context.texture(format.format, false, readWrite);
		fill("fill", texture, 0, size);
		context.check(texture, 0, format.srgb, format.bgra, std::string("a kernel writes ") + format.name);

		texture = context.texture(format.format, false, readWrite);
		fill("fill_half", texture, 37, size);
		context.check(texture, 0, format.srgb, format.bgra, std::string("a kernel writes ") + format.name + " as half, at texture index 37");

		// a level chosen when the kernel runs
		texture = context.texture(format.format, true, readWrite);
		const uint32_t level = 2;
		auto levelBuffer = context.buffer(&level, sizeof(level));
		context.dispatch("fill_level", size >> level, [&](auto& encoder) {
			encoder.setBuffer(colorBuffer, 0, 0);
			encoder.setBuffer(levelBuffer, 0, 1);
			encoder.setTexture(texture, 0);
		});
		context.check(texture, level, format.srgb, format.bgra, std::string("a kernel writes level 2 of ") + format.name);

		// a chain of levels, each made from the one before through views of one level: the colour stays the same
		texture = context.texture(format.format, true, readWrite);
		auto levelView = [&](size_t index) {
			return texture->newTextureView(format.format, Indium::TextureType::e2D, Indium::Range<size_t> { index, 1 }, Indium::Range<size_t> { 0, 1 });
		};
		fill("fill", levelView(0), 0, size);
		context.check(texture, 0, format.srgb, format.bgra, std::string("a kernel writes a view of level 0 of ") + format.name);
		for (size_t next = 1; next <= 3; ++next) {
			context.dispatch("halve", size >> next, [&](auto& encoder) {
				encoder.setTexture(levelView(next - 1), 0);
				encoder.setTexture(levelView(next), 1);
			});
		}
		context.check(texture, 3, format.srgb, format.bgra, std::string("a kernel makes level 3 of ") + format.name + " from the levels before");

		// a fragment function
		texture = context.texture(format.format, false, readWrite);
		Indium::RenderPipelineDescriptor pipelineDescriptor {};
		pipelineDescriptor.vertexFunction = context.library->newFunction("cover");
		pipelineDescriptor.fragmentFunction = context.library->newFunction("fill_fragment");
		pipelineDescriptor.colorAttachments.emplace_back();
		pipelineDescriptor.colorAttachments[0].pixelFormat = PixelFormat::RGBA8Unorm;
		auto pipeline = context.device->newRenderPipelineState(pipelineDescriptor);
		Indium::RenderPassDescriptor pass {};
		pass.colorAttachments.emplace_back();
		pass.colorAttachments[0].texture = context.texture(PixelFormat::RGBA8Unorm, false, TextureUsage::RenderTarget);
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		auto commandBuffer = context.queue->commandBuffer();
		auto encoder = commandBuffer->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(pipeline);
		encoder->setFragmentTexture(texture, 0);
		encoder->setFragmentBuffer(colorBuffer, 0, 0);
		encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();
		context.check(texture, 0, format.srgb, format.bgra, std::string("a fragment function writes ") + format.name);
	}

	// the pixel format of the view that is bound decides, not that of its texture
	auto linear = context.texture(PixelFormat::RGBA8Unorm, false, readWrite | TextureUsage::PixelFormatView);
	fill("fill", linear->newTextureView(PixelFormat::RGBA8Unorm_sRGB), 0, size);
	context.check(linear, 0, true, false, "a kernel writes an sRGB view of RGBA8Unorm");
	auto srgb = context.texture(PixelFormat::RGBA8Unorm_sRGB, false, readWrite | TextureUsage::PixelFormatView);
	fill("fill", srgb->newTextureView(PixelFormat::RGBA8Unorm), 0, size);
	context.check(srgb, 0, false, false, "a kernel writes an RGBA8Unorm view of an sRGB texture");
}

}

int main() {
	Indium::init(nullptr, 0, getenv("INDIUM_TEST_VALIDATION") != nullptr);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		Context context;
		context.device = Indium::createSystemDefaultDevice();
		std::printf("device: %s\n", context.device->name().c_str());
		// the bounded wait lets the thread see the flag even if the wakeup comes before it waits
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				context.device->pollEvents(100000000);
			}
		});
		context.queue = context.device->newCommandQueue();
		context.library = context.device->newLibrary(srgb_shader_write_metallib, srgb_shader_write_metallib_len);
		report(context.library != nullptr, "the library loads");
		if (context.library) {
			try {
				run(context);
			} catch (const std::exception& e) {
				report(false, e.what());
			}
		}

		keepPollingDevice = false;
		context.device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
