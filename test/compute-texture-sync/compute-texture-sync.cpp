// Copyright (C) 2026 Darling Developers
//
// A command buffer synchronizes the textures its encoders touch: it waits for the command buffers that touched them
// before and signals the ones that come after. A texture that something presents (a drawable) also hands the
// presentation engine a semaphore that the command buffer signals when it writes the texture. Render and blit encoders
// took part; a compute encoder did not, so a kernel that wrote a drawable left nothing for the presentation to wait for,
// and the drawable's precommit work (QuartzCore's copies what was rendered into the image the compositor reads) did not
// run. Only a presentable texture gets that semaphore: no one waits for the one of a texture that indium made itself.
//
// Drawables need a window, so a texture of the shape of QuartzCore's CAMetalDrawableTexture stands in: a class of its
// own over PrivateTexture, with an image that is rendered to and an internal one that precommit() copies it into, and
// nothing that says whether it is presented. The kernel is write_2d of the texture-write test, which writes the texture
// at index 0; textures set beside it are not accessed, but the command buffer goes by the textures an encoder was given.
// Prints SKIP and exits 0 without a Vulkan device.

#include "texture-write.h"

#include <indium/buffer.private.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/indium.hpp>
#include <indium/texture.private.hpp>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

namespace DynamicVK = Indium::DynamicVK;

const size_t kWidth = 8;
const size_t kHeight = 4;

std::shared_ptr<Indium::PrivateTexture> makeImage(const std::shared_ptr<Indium::Device>& device, Indium::TextureUsage usage) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = Indium::TextureType::e2D;
	descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
	descriptor.width = kWidth;
	descriptor.height = kHeight;
	descriptor.usage = usage;
	return std::dynamic_pointer_cast<Indium::PrivateTexture>(device->newTexture(descriptor));
}

// Stands in for a drawable's texture. Like CAMetalDrawableTexture it derives from PrivateTexture alone, overrides
// precommit() to copy the image that is rendered to into an internal one, and does not override isPresentable().
class DrawableStandIn: public Indium::PrivateTexture {
	std::shared_ptr<Indium::PrivateTexture> _rendered;
	std::shared_ptr<Indium::PrivateTexture> _internal;

public:
	unsigned precommits = 0;

	DrawableStandIn(const std::shared_ptr<Indium::Device>& device, Indium::TextureUsage usage):
		Indium::PrivateTexture(std::dynamic_pointer_cast<Indium::PrivateDevice>(device)),
		_rendered(makeImage(device, usage)),
		_internal(makeImage(device, Indium::TextureUsage::ShaderRead))
	{
		// not what the kernel writes, whatever the memory held before
		std::vector<float> stale(kWidth * kHeight * 4, -1);
		_internal->replaceRegion(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { kWidth, kHeight, 1 } }, 0, stale.data(), kWidth * 4 * sizeof(float));
	}

	// the texels of the internal image, which is what a compositor would show
	std::vector<float> presentedTexels() {
		std::vector<float> texels(kWidth * kHeight * 4, -2);
		_internal->getBytes(Indium::Region { Indium::Origin { 0, 0, 0 }, Indium::Size { kWidth, kHeight, 1 } }, 0, texels.data(), kWidth * 4 * sizeof(float));
		return texels;
	}

	virtual void precommit(std::shared_ptr<Indium::PrivateCommandBuffer> cmdbuf) override {
		++precommits;

		VkImageMemoryBarrier barriers[2];
		barriers[0] = {};
		barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barriers[0].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		barriers[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[0].image = _rendered->image();
		barriers[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		barriers[1] = barriers[0];
		barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barriers[1].image = _internal->image();
		DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);

		VkImageCopy region {};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.dstSubresource = region.srcSubresource;
		region.extent = { static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight), 1 };
		DynamicVK::vkCmdCopyImage(cmdbuf->commandBuffer(), _rendered->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, _internal->image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

		// both are general again for whatever uses them next
		for (auto& barrier: barriers) {
			barrier.srcAccessMask = barrier.dstAccessMask;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.oldLayout = barrier.newLayout;
			barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		}
		DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
	}

	virtual VkImageView imageView() override { return _rendered->imageView(); }
	virtual VkImage image() override { return _rendered->image(); }
	virtual VkImageLayout imageLayout() override { return _rendered->imageLayout(); }

	virtual Indium::TextureType textureType() const override { return _rendered->textureType(); }
	virtual Indium::PixelFormat pixelFormat() const override { return _rendered->pixelFormat(); }
	virtual size_t width() const override { return _rendered->width(); }
	virtual size_t height() const override { return _rendered->height(); }
	virtual size_t depth() const override { return _rendered->depth(); }
	virtual size_t mipmapLevelCount() const override { return _rendered->mipmapLevelCount(); }
	virtual size_t arrayLength() const override { return _rendered->arrayLength(); }
	virtual size_t sampleCount() const override { return _rendered->sampleCount(); }
	virtual bool framebufferOnly() const override { return false; }
	virtual Indium::TextureUsage usage() const override { return _rendered->usage(); }
	virtual bool allowGPUOptimizedContents() const override { return true; }
	virtual bool shareable() const override { return false; }
	virtual Indium::TextureSwizzleChannels swizzle() const override { return {}; }

	virtual void replaceRegion(Indium::Region, size_t, const void*, size_t) override {
		throw std::logic_error("not something a drawable does");
	}
	virtual void replaceRegion(Indium::Region, size_t, size_t, const void*, size_t, size_t) override {
		throw std::logic_error("not something a drawable does");
	}
};

// a texture buffer over a buffer of its own
std::shared_ptr<Indium::BufferTexture> makeTextureBuffer(const std::shared_ptr<Indium::Device>& device, Indium::TextureUsage usage) {
	Indium::TextureDescriptor descriptor {};
	descriptor.textureType = Indium::TextureType::eTextureBuffer;
	descriptor.pixelFormat = Indium::PixelFormat::RGBA32Float;
	descriptor.width = 4;
	descriptor.usage = usage;
	auto buffer = std::dynamic_pointer_cast<Indium::PrivateBuffer>(device->newBuffer(4 * 16, Indium::ResourceOptions::StorageModeShared));
	return std::make_shared<Indium::BufferTexture>(std::dynamic_pointer_cast<Indium::PrivateDevice>(device), descriptor, buffer, 0);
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

		const auto readWrite = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
		auto makeTarget = [&]() -> std::shared_ptr<Indium::Texture> {
			return makeImage(device, readWrite);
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

		// a drawable that the kernel writes: the presentation waits for the kernel, and shows what it wrote
		{
			auto drawable = std::make_shared<DrawableStandIn>(device, readWrite);
			run(drawable, {});
			report(drawable->synchronizePresentation() != nullptr, "a drawable a kernel writes has a presentation semaphore to wait for");
			report(drawable->precommits == 1, "its precommit work runs once");
			bool presented = true;
			auto texels = drawable->presentedTexels();
			for (size_t y = 0; y < kHeight; ++y) {
				for (size_t x = 0; x < kWidth; ++x) {
					const float* texel = &texels[(y * kWidth + x) * 4];
					presented = presented && texel[0] == x && texel[1] == y && texel[2] == x + y && texel[3] == 1;
				}
			}
			report(presented, "and what is presented is what the kernel wrote");
		}

		// a drawable the kernel can only read is acquired, and nothing signals a semaphore for it
		{
			auto read = std::make_shared<DrawableStandIn>(device, Indium::TextureUsage::ShaderRead);
			run(makeTarget(), { read });
			report(read->synchronizePresentation() == nullptr, "a drawable the kernel can only read has no presentation semaphore");
			report(acquisitions(read) == 1, "and is acquired like the one it writes");
		}

		// a texture that indium made has none, however often it is written: no one would wait for it, and the next
		// command buffer to write it would take it away while the first one's signal may be pending
		{
			auto buffer = makeTextureBuffer(device, readWrite);
			auto target = makeTarget();
			run(target, { buffer });
			report(buffer->synchronizePresentation() == nullptr, "a texture buffer a kernel writes has no presentation semaphore");
			report(std::dynamic_pointer_cast<Indium::PrivateTexture>(target)->synchronizePresentation() == nullptr, "nor has an ordinary texture");
			run(makeTarget(), { buffer });
			report(buffer->synchronizePresentation() == nullptr && acquisitions(buffer) == 2, "nor after a second command buffer writes it, which is ordered after the first");
		}

		// a texture that a later setTexture replaced was still used by the dispatches between
		{
			auto first = makeTextureBuffer(device, readWrite);
			auto second = makeTextureBuffer(device, readWrite);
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
