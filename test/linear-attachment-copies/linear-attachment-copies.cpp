// Copyright (C) 2026 Lubos Dolezel
//
// A render pass whose color attachments are a texture with a linear image (here the rows of a buffer, as
// Buffer::newTexture() makes it; an imported DMA-BUF is the other kind) and an optimally tiled texture. On the
// NVIDIA proprietary driver such a pass faults the GPU channel at its first draw, so there the pass renders to an
// optimally tiled copy of the linear texture, which is loaded from it before the pass and written back after it
// (PrivateDevice::rendersLinearAttachmentsThroughCopies()). This checks, both ways where the device allows it:
//  - the triangle that the pass draws lands in the buffer, and the pixels it does not cover keep what the buffer
//    held before (the load action is Load);
//  - the other attachment holds its clear color;
//  - with copies, a pass whose linear attachment is stored with DontCare leaves the buffer alone;
//  - a pass with only the linear attachment renders to it directly.
// The shaders are test/fill-mode-depth-clip's. Prints SKIP and exits 0 without a Vulkan device.

#include "graphics-spv.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/device.private.hpp>
#include <indium/texture.private.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

// BGRA8Unorm: a uint32_t pixel is 0xAARRGGBB
constexpr size_t size = 64;
constexpr size_t bytesPerRow = 1024;
constexpr uint32_t background = 0xFF336699u;
constexpr uint32_t red = 0xFFFF0000u;
constexpr uint32_t blue = 0xFF0000FFu;
constexpr size_t center = (size / 2 - 1) * size + size / 2;

PFN_vkCreateImage originalCreateImage;
unsigned optimalImages = 0;

VkResult VKAPI_CALL countImage(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* allocator, VkImage* image) {
	if (info->tiling == VK_IMAGE_TILING_OPTIMAL && info->extent.width == size && info->extent.height == size) {
		++optimalImages;
	}
	return originalCreateImage(device, info, allocator, image);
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
		auto privateDevice = std::dynamic_pointer_cast<Indium::PrivateDevice>(device);
		if (!privateDevice || !Indium::DynamicVK::vkCreateImage.resolve()) {
			return 3;
		}
		originalCreateImage = reinterpret_cast<PFN_vkCreateImage>(Indium::DynamicVK::vkCreateImage.pointer);
		Indium::DynamicVK::vkCreateImage.pointer = reinterpret_cast<void*>(countImage);
		const bool faultsOnLinear = privateDevice->rendersLinearAttachmentsThroughCopies();

		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		auto buffer = device->newBuffer(bytesPerRow * size, Indium::ResourceOptions::StorageModeShared);
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::BGRA8Unorm, size, size, false);
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
		auto linear = buffer ? buffer->newTexture(descriptor, 0, bytesPerRow) : nullptr;
		auto concrete = std::dynamic_pointer_cast<Indium::ConcreteTexture>(linear);
		if (!concrete || !concrete->hasLinearImage()) {
			std::printf("SKIP the device gives the rows of a buffer no linear image\n");
		}

		descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
		auto optimized = device->newTexture(descriptor);

		Indium::LibraryReflection reflection;
		reflection.functions["smallVertex"].functionType = Indium::FunctionType::Vertex;
		reflection.functions["redFragment"].functionType = Indium::FunctionType::Fragment;
		std::string error;
		auto library = device->newLibrary(graphics_spv, graphics_spv_len, reflection, &error);
		report(library != nullptr, "the module loads");

		auto pipelineWith = [&](size_t attachments) {
			// the fragment function writes color 0; color 1 is cleared and kept
			Indium::RenderPipelineDescriptor pipeline {};
			pipeline.vertexFunction = library->newFunction("smallVertex");
			pipeline.fragmentFunction = library->newFunction("redFragment");
			pipeline.colorAttachments.resize(attachments);
			for (auto& attachment: pipeline.colorAttachments) {
				attachment.pixelFormat = Indium::PixelFormat::BGRA8Unorm;
			}
			if (attachments > 1) {
				pipeline.colorAttachments[1].writeMask = Indium::ColorWriteMask::None;
			}
			return device->newRenderPipelineState(pipeline);
		};

		auto row = [&](size_t index) {
			return reinterpret_cast<uint32_t*>(static_cast<char*>(buffer->contents()) + index / size * bytesPerRow) + index % size;
		};
		auto fill = [&]() {
			for (size_t index = 0; index < size * size; ++index) {
				*row(index) = background;
			}
		};
		// draws the triangle into the linear texture, with the optimized one as color 1 when `pair`; true once the work is done
		auto draw = [&](const std::shared_ptr<Indium::RenderPipelineState>& pipeline, bool pair, Indium::StoreAction store) {
			Indium::RenderPassDescriptor pass {};
			pass.colorAttachments.resize(pair ? 2 : 1);
			pass.colorAttachments[0].texture = linear;
			pass.colorAttachments[0].loadAction = Indium::LoadAction::Load;
			pass.colorAttachments[0].storeAction = store;
			if (pair) {
				pass.colorAttachments[1].texture = optimized;
				pass.colorAttachments[1].clearColor = Indium::ClearColor(0, 0, 1, 1);
				pass.colorAttachments[1].loadAction = Indium::LoadAction::Clear;
				pass.colorAttachments[1].storeAction = Indium::StoreAction::Store;
			}
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->renderCommandEncoder(pass);
			encoder->setRenderPipelineState(pipeline);
			encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			return true;
		};

		auto pair = library && concrete && concrete->hasLinearImage() && optimized ? pipelineWith(2) : nullptr;
		auto single = pair ? pipelineWith(1) : nullptr;
		if (pair && single) {
			for (bool copies: { false, true }) {
				// the device that faults is not asked to render to the linear image beside another attachment
				if (!copies && faultsOnLinear) {
					std::printf("SKIP rendering beside the linear attachment directly: the driver faults\n");
					continue;
				}
				privateDevice->setRendersLinearAttachmentsThroughCopies(copies);
				const char* way = copies ? "through a copy" : "directly";
				char what[160];

				fill();
				unsigned before = optimalImages;
				bool completed = draw(pair, true, Indium::StoreAction::Store);
				std::snprintf(what, sizeof(what), "the pass beside another attachment completes (%s)", way);
				report(completed, what);
				std::snprintf(what, sizeof(what), "the pass makes %s optimal copy of the linear texture (%s)", copies ? "an" : "no", way);
				report((optimalImages != before) == copies, what);
				std::snprintf(what, sizeof(what), "the buffer holds the triangle over what it held (%s)", way);
				report(*row(center) == red && *row(0) == background && *row(size * size - 1) == background, what);
				std::vector<uint32_t> kept(size * size);
				std::fill(kept.begin(), kept.end(), 0u);
				auto readBack = queue->commandBuffer();
				auto staging = device->newBuffer(size * size * 4, Indium::ResourceOptions::StorageModeShared);
				auto blit = readBack->blitCommandEncoder();
				blit->copy(optimized, 0, 0, Indium::Origin { 0, 0, 0 }, Indium::Size { size, size, 1 }, staging, 0, size * 4, size * size * 4);
				blit->endEncoding();
				readBack->commit();
				readBack->waitUntilCompleted();
				std::memcpy(kept.data(), staging->contents(), kept.size() * 4);
				std::snprintf(what, sizeof(what), "color 1 holds its clear color (%s)", way);
				report(kept[center] == blue && kept[0] == blue, what);

				if (copies) {
					fill();
					report(draw(pair, true, Indium::StoreAction::DontCare) && *row(center) == background,
						"a linear attachment stored with DontCare is not written back");
				}

				fill();
				before = optimalImages;
				completed = draw(single, false, Indium::StoreAction::Store);
				std::snprintf(what, sizeof(what), "a pass with only the linear attachment renders to it directly (%s)", way);
				report(completed && optimalImages == before && *row(center) == red && *row(0) == background, what);
			}
			privateDevice->setRendersLinearAttachmentsThroughCopies(faultsOnLinear);
		}

		Indium::DynamicVK::vkCreateImage.pointer = reinterpret_cast<void*>(originalCreateImage);

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
