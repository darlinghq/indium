// Copyright (C) 2026 Darling Developers
//
// A command buffer synchronizes the textures its encoders touch: it waits for the command buffers that touched them
// before and signals the ones that come after. A texture that something presents (a drawable) also hands the
// presentation engine a semaphore that the command buffer signals when it writes the texture. Render and blit encoders
// took part; a compute encoder did not, so a kernel that wrote a drawable left nothing for the presentation to wait for.
// Only a presentable texture gets that semaphore: no one waits for the one of a texture buffer that a kernel writes.
//
// Drawables need a window, so a texture buffer that says it is presentable stands in. The kernel is write_2d of the
// texture-write test, which writes the texture at index 0; the stand-ins are set beside it without being read, because
// the command buffer goes by the textures an encoder was given.
// Prints SKIP and exits 0 without a Vulkan device.

#include "texture-write.h"

#include <indium/buffer.private.hpp>
#include <indium/device.private.hpp>
#include <indium/indium.hpp>
#include <indium/texture.private.hpp>

#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

// a texture buffer that stands in for a drawable
class PresentableTexture: public Indium::BufferTexture {
public:
	using Indium::BufferTexture::BufferTexture;

	virtual bool isPresentable() const override {
		return true;
	}
};

// a texture buffer of the class `Texture`, over a buffer of its own
template<typename Texture>
std::shared_ptr<Texture> makeTextureBuffer(const std::shared_ptr<Indium::Device>& device, Indium::TextureUsage usage) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = Indium::TextureType::eTextureBuffer;
	descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
	descriptor.width = 4;
	descriptor.usage = usage;
	auto buffer = std::dynamic_pointer_cast<Indium::PrivateBuffer>(device->newBuffer(4 * 16, Indium::ResourceOptions::StorageModeShared));
	return std::make_shared<Texture>(std::dynamic_pointer_cast<Indium::PrivateDevice>(device), descriptor, buffer, 0);
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto all = Indium::copyAllDevices();
		if (all.empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();
		auto library = device->newLibrary(texture_write_metallib, texture_write_metallib_len);
		auto pipeline = device->newComputePipelineState(library->newFunction("write_2d"));

		auto makeTarget = [&]() {
			Indium::TextureDescriptor descriptor {};
			descriptor.textureType = Indium::TextureType::e2D;
			descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
			descriptor.width = 8;
			descriptor.height = 4;
			descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
			return device->newTexture(descriptor);
		};

		// writes `target` with the kernel in a command buffer of its own, with `others` set beside it
		auto run = [&](const std::shared_ptr<Indium::Texture>& target, const std::vector<std::shared_ptr<Indium::Texture>>& others) {
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(pipeline);
			encoder->setTexture(target, 0);
			for (size_t i = 0; i < others.size(); ++i) {
				encoder->setTexture(others[i], i + 1);
			}
			encoder->dispatchThreads(Indium::Size { 8, 4, 1 }, Indium::Size { 1, 1, 1 });
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
		};

		// how many command buffers acquired the texture's timeline semaphore before this call: the value the next one waits
		// for, so a command buffer that uses the texture afterwards would wait forever, and this goes last
		auto acquisitions = [](const std::shared_ptr<Indium::Texture>& texture) {
			uint64_t waitValue = 0, signalValue = 0;
			std::shared_ptr<Indium::BinarySemaphore> extraWait;
			std::dynamic_pointer_cast<Indium::PrivateTexture>(texture)->acquire(waitValue, extraWait, signalValue);
			return waitValue;
		};

		const auto readWrite = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
		report(pipeline != nullptr, "the write_2d kernel loads");

		// the texture the kernel writes
		{
			auto target = makeTarget();
			auto twice = makeTarget();
			auto untouched = makeTarget();
			run(target, {});
			run(twice, {});
			run(twice, {});
			report(acquisitions(target) == 1, "a texture a kernel writes is acquired by the command buffer");
			report(acquisitions(twice) == 2, "and by the next command buffer that writes it, which waits for the first");
			report(acquisitions(untouched) == 0, "a texture the command buffer does not use is not acquired");
		}

		// the presentation semaphore, for a texture that something presents and that the kernel may write
		{
			auto written = makeTextureBuffer<PresentableTexture>(device, readWrite);
			auto read = makeTextureBuffer<PresentableTexture>(device, Indium::TextureUsage::ShaderRead);
			run(makeTarget(), { written, read });
			report(written->synchronizePresentation() != nullptr, "a presentable texture the kernel may write has a presentation semaphore to wait for");
			report(read->synchronizePresentation() == nullptr, "one the kernel can only read has none");
			report(acquisitions(read) == 1, "and is acquired like the one it writes");
		}

		// a texture nothing presents has none, however often it is written: no one would wait for it, and the next
		// command buffer to write it would take it away while the first one's signal may be pending
		{
			auto buffer = makeTextureBuffer<Indium::BufferTexture>(device, readWrite);
			run(makeTarget(), { buffer });
			report(buffer->synchronizePresentation() == nullptr, "a texture buffer a kernel writes has no presentation semaphore");
			run(makeTarget(), { buffer });
			report(buffer->synchronizePresentation() == nullptr && acquisitions(buffer) == 2, "nor after a second command buffer writes it, which is ordered after the first");
		}

		// a texture that a later setTexture replaced was still used by the dispatches between
		{
			auto first = makeTextureBuffer<Indium::BufferTexture>(device, readWrite);
			auto second = makeTextureBuffer<Indium::BufferTexture>(device, readWrite);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(pipeline);
			encoder->setTexture(makeTarget(), 0);
			encoder->setTexture(first, 1);
			encoder->dispatchThreads(Indium::Size { 8, 4, 1 }, Indium::Size { 1, 1, 1 });
			encoder->setTexture(second, 1);
			encoder->dispatchThreads(Indium::Size { 8, 4, 1 }, Indium::Size { 1, 1, 1 });
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			report(acquisitions(first) == 1 && acquisitions(second) == 1, "a texture a later setTexture replaced is acquired too");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
