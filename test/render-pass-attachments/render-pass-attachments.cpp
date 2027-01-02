// Copyright (C) 2026 Darling Developers
//
// Render pass attachment handling, without drawing:
//  - an attachment is only discarded by a Clear; after a DontCare pass its contents are whatever
//    the earlier pass left (Metal leaves them undefined, so preserving them is conforming);
//  - a pass may have only a depth attachment, or a gap in its color attachments;
//  - depth and stencil may be attached together from one combined-format texture;
//  - attachments of different sizes render to the area all of them cover, which renderTargetWidth and
//    renderTargetHeight limit further; what lies outside of it is left alone;
//  - a descriptor that was default-initialized (a local `Indium::RenderPassDescriptor descriptor;` leaves
//    members without an initializer indeterminate) has Metal's defaults.

#include <indium/indium.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

std::shared_ptr<Indium::Texture> newTarget(Indium::Device* device, Indium::PixelFormat format) {
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, 4, 4, false);
	descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
	return device->newTexture(descriptor);
}

// Runs one render pass with no draws. Returns false if Indium refused the pass.
bool runPass(Indium::CommandQueue* queue, const Indium::RenderPassDescriptor& descriptor, const char* what) {
	try {
		auto commandBuffer = queue->commandBuffer();
		auto encoder = commandBuffer->renderCommandEncoder(descriptor);
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();
		return true;
	} catch (const std::exception& e) {
		std::printf("     %s: %s\n", what, e.what());
		return false;
	}
}

Indium::RenderPassColorAttachmentDescriptor colorAttachment(std::shared_ptr<Indium::Texture> texture, Indium::LoadAction loadAction, Indium::StoreAction storeAction) {
	Indium::RenderPassColorAttachmentDescriptor attachment {};
	attachment.texture = texture;
	attachment.loadAction = loadAction;
	attachment.storeAction = storeAction;
	attachment.clearColor = Indium::ClearColor(1, 0, 0, 1);
	return attachment;
}

bool allPixels(Indium::Texture* texture, uint32_t rgba) {
	std::vector<uint32_t> pixels(16, 0);
	texture->getBytes(Indium::Region::make2D(0, 0, 4, 4), 0, pixels.data(), 4 * 4);
	for (auto pixel: pixels) {
		if (pixel != rgba) {
			std::printf("     pixel %08x, expected %08x\n", pixel, rgba);
			return false;
		}
	}
	return true;
}

constexpr uint32_t untouched = 0x11111111;

std::shared_ptr<Indium::Texture> newSized(Indium::Device* device, Indium::PixelFormat format, size_t size, bool mipmapped = false) {
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, size, size, mipmapped);
	descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
	return device->newTexture(descriptor);
}

std::shared_ptr<Indium::Texture> newFilled(Indium::Device* device, size_t size, bool mipmapped = false) {
	auto texture = newSized(device, Indium::PixelFormat::RGBA8Unorm, size, mipmapped);
	for (size_t level = 0; level < texture->mipmapLevelCount(); ++level) {
		size_t extent = size >> level;
		std::vector<uint32_t> pixels(extent * extent, untouched);
		texture->replaceRegion(Indium::Region::make2D(0, 0, extent, extent), level, pixels.data(), extent * 4);
	}
	return texture;
}

// True if a level of `size` pixels square holds `inside` in its first `area` pixels square and `outside` elsewhere.
bool clearedArea(Indium::Texture* texture, size_t size, size_t area, uint32_t inside, uint32_t outside, size_t level = 0) {
	std::vector<uint32_t> pixels(size * size, 0);
	texture->getBytes(Indium::Region::make2D(0, 0, size, size), level, pixels.data(), size * 4);
	for (size_t y = 0; y < size; ++y) {
		for (size_t x = 0; x < size; ++x) {
			const uint32_t expected = x < area && y < area ? inside : outside;
			if (pixels[y * size + x] != expected) {
				std::printf("     pixel %zu,%zu is %08x, expected %08x\n", x, y, pixels[y * size + x], expected);
				return false;
			}
		}
	}
	return true;
}

Indium::RenderPassDepthAttachmentDescriptor clearedDepth(std::shared_ptr<Indium::Texture> texture) {
	Indium::RenderPassDepthAttachmentDescriptor attachment {};
	attachment.texture = texture;
	attachment.loadAction = Indium::LoadAction::Clear;
	attachment.storeAction = Indium::StoreAction::DontCare;
	return attachment;
}

// Makes a T the way `T t;` does, in memory that held something else before: whatever a constructor leaves
// alone is not zero.
template<typename T>
struct DefaultInitialized {
	alignas(T) unsigned char storage[sizeof(T)];

	DefaultInitialized() {
		std::memset(storage, 0xaa, sizeof(storage));
		new (storage) T;
	}

	~DefaultInitialized() {
		get().~T();
	}

	T& get() {
		return *std::launder(reinterpret_cast<T*>(storage));
	}
};

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		DefaultInitialized<Indium::RenderPassDescriptor> pass;
		const auto& descriptor = pass.get();
		report(descriptor.renderTargetWidth == 0 && descriptor.renderTargetHeight == 0 &&
				descriptor.renderTargetArrayLength == 0 && descriptor.defaultRasterSampleCount == 0 &&
				descriptor.tileWidth == 0 && descriptor.tileHeight == 0 &&
				descriptor.imageblockSampleLength == 0 && descriptor.threadgroupMemoryLength == 0,
			"a default-initialized RenderPassDescriptor has no sizes");

		DefaultInitialized<Indium::RenderPassDepthAttachmentDescriptor> depth;
		report(depth.get().clearDepth == 1.0 && depth.get().depthResolveFilter == Indium::MultisampleDepthResolveFilter::Sample0,
			"a default-initialized depth attachment clears to 1 and resolves with sample 0");

		DefaultInitialized<Indium::RenderPassStencilAttachmentDescriptor> stencil;
		report(stencil.get().clearStencil == 0 && stencil.get().stencilResolveFilter == Indium::MultisampleStencilResolveFilter::Sample0,
			"a default-initialized stencil attachment clears to 0 and resolves with sample 0");
	}

	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			return 0;
		}

		bool keepPollingDevice = true;
		std::thread devicePollingThread([device, &keepPollingDevice]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto queue = device->newCommandQueue();
		constexpr uint32_t red = 0xff0000ff; // RGBA8 (1, 0, 0, 1), little endian

		auto color = newTarget(device.get(), Indium::PixelFormat::RGBA8Unorm);
		Indium::RenderPassDescriptor clear {};
		clear.colorAttachments.push_back(colorAttachment(color, Indium::LoadAction::Clear, Indium::StoreAction::Store));
		report(runPass(queue.get(), clear, "clear") && allPixels(color.get(), red), "a Clear pass writes the clear color");

		Indium::RenderPassDescriptor dontCare {};
		dontCare.colorAttachments.push_back(colorAttachment(color, Indium::LoadAction::DontCare, Indium::StoreAction::DontCare));
		report(runPass(queue.get(), dontCare, "dont care") && allPixels(color.get(), red), "a DontCare pass leaves the contents alone");

		Indium::RenderPassDescriptor gap {};
		gap.colorAttachments.push_back(Indium::RenderPassColorAttachmentDescriptor {});
		gap.colorAttachments.push_back(colorAttachment(color, Indium::LoadAction::Load, Indium::StoreAction::Store));
		report(runPass(queue.get(), gap, "gap") && allPixels(color.get(), red), "a pass with an unused color attachment slot");

		Indium::RenderPassDescriptor depthOnly {};
		depthOnly.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
		depthOnly.depthAttachment->texture = newTarget(device.get(), Indium::PixelFormat::Depth32Float);
		depthOnly.depthAttachment->loadAction = Indium::LoadAction::Clear;
		depthOnly.depthAttachment->storeAction = Indium::StoreAction::Store;
		depthOnly.depthAttachment->clearDepth = 0.5;
		report(runPass(queue.get(), depthOnly, "depth only"), "a pass with only a depth attachment");

		auto depthStencil = newTarget(device.get(), Indium::PixelFormat::Depth32Float_Stencil8);
		Indium::RenderPassDescriptor combined {};
		combined.colorAttachments.push_back(colorAttachment(color, Indium::LoadAction::Load, Indium::StoreAction::Store));
		combined.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
		combined.depthAttachment->texture = depthStencil;
		combined.depthAttachment->loadAction = Indium::LoadAction::Clear;
		combined.depthAttachment->clearDepth = 1.0;
		combined.stencilAttachment = Indium::RenderPassStencilAttachmentDescriptor {};
		combined.stencilAttachment->texture = depthStencil;
		combined.stencilAttachment->loadAction = Indium::LoadAction::Clear;
		combined.stencilAttachment->clearStencil = 0x80;
		report(runPass(queue.get(), combined, "depth and stencil"), "depth and stencil from one texture");

		const auto rgba8 = Indium::PixelFormat::RGBA8Unorm;
		const auto depth32 = Indium::PixelFormat::Depth32Float;
		auto clearColorPass = [](std::shared_ptr<Indium::Texture> texture) {
			Indium::RenderPassDescriptor descriptor {};
			descriptor.colorAttachments.push_back(colorAttachment(texture, Indium::LoadAction::Clear, Indium::StoreAction::Store));
			return descriptor;
		};

		{
			auto large = newFilled(device.get(), 64);
			auto pass = clearColorPass(large);
			pass.depthAttachment = clearedDepth(newSized(device.get(), depth32, 32));
			report(runPass(queue.get(), pass, "small depth") && clearedArea(large.get(), 64, 32, red, untouched),
				"a depth attachment smaller than the color attachment limits the render area");

			pass.colorAttachments[0].loadAction = Indium::LoadAction::Load;
			report(runPass(queue.get(), pass, "load") && clearedArea(large.get(), 64, 32, red, untouched),
				"Load and Store keep the contents inside and outside of the render area");
		}
		{
			auto small = newFilled(device.get(), 32);
			auto pass = clearColorPass(small);
			pass.depthAttachment = clearedDepth(newSized(device.get(), depth32, 64));
			report(runPass(queue.get(), pass, "large depth") && clearedArea(small.get(), 32, 32, red, untouched),
				"a color attachment smaller than the depth attachment");
		}
		{
			auto large = newFilled(device.get(), 64);
			auto small = newFilled(device.get(), 32);
			auto pass = clearColorPass(large);
			pass.colorAttachments.push_back(colorAttachment(small, Indium::LoadAction::Clear, Indium::StoreAction::Store));
			report(runPass(queue.get(), pass, "two colors") && clearedArea(large.get(), 64, 32, red, untouched) &&
					clearedArea(small.get(), 32, 32, red, untouched),
				"color attachments of different sizes");
		}
		{
			auto mipmapped = newFilled(device.get(), 64, true);
			auto pass = clearColorPass(mipmapped);
			pass.colorAttachments[0].level = 1;
			pass.depthAttachment = clearedDepth(newSized(device.get(), depth32, 16));
			report(runPass(queue.get(), pass, "level") && clearedArea(mipmapped.get(), 32, 16, red, untouched, 1),
				"a mipmap level with a smaller depth attachment");
		}
		{
			auto large = newFilled(device.get(), 64);
			auto pass = clearColorPass(large);
			pass.renderTargetWidth = 32;
			pass.renderTargetHeight = 32;
			report(runPass(queue.get(), pass, "render target size") && clearedArea(large.get(), 64, 32, red, untouched),
				"renderTargetWidth and renderTargetHeight limit the render area");
		}
		{
			auto sliced = [&](Indium::PixelFormat format, size_t size, size_t slices) {
				auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, size, size, false);
				descriptor.textureType = Indium::TextureType::e2DArray;
				descriptor.arrayLength = slices;
				descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
				return device->newTexture(descriptor);
			};
			Indium::RenderPassDescriptor pass = clearColorPass(sliced(rgba8, 64, 2));
			pass.depthAttachment = clearedDepth(sliced(depth32, 32, 3));
			pass.renderTargetArrayLength = 2;
			report(runPass(queue.get(), pass, "layers"), "layered attachments of different sizes and slice counts");
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	return failures ? 1 : 0;
}
