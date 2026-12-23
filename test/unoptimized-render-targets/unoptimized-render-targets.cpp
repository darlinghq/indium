// Copyright (C) 2026 Lubos Dolezel
//
// Textures in shared or managed storage whose descriptor has allowGPUOptimizedContents off. The CPU reaches the
// pixels of such a texture only through replaceRegion and getBytes, which copy through a buffer, so the hint does
// not change what the texture holds. This checks that:
//  - the image of such a texture is optimally tiled, and its memory is the type private storage would get;
//  - one of them is a color attachment of a draw beside a texture with GPU-optimized contents, and the draw renders
//    into both (when the first was a linear image, the NVIDIA driver faulted the GPU channel at that draw);
//  - replaceRegion and getBytes still give back the bytes written.
// The shaders are test/fill-mode-depth-clip's. Prints SKIP and exits 0 without a Vulkan device.

#include "graphics-spv.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/device.private.hpp>
#include <indium/texture.private.hpp>

#include <cstdint>
#include <cstdio>
#include <map>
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

PFN_vkCreateImage originalCreateImage;
PFN_vkAllocateMemory originalAllocateMemory;
PFN_vkBindImageMemory originalBindImageMemory;
std::map<VkImage, VkImageTiling> imageTiling;
std::map<VkDeviceMemory, uint32_t> memoryType;
std::map<VkImage, uint32_t> imageMemoryType;

VkResult VKAPI_CALL recordImage(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* allocator, VkImage* image) {
	auto result = originalCreateImage(device, info, allocator, image);
	if (result == VK_SUCCESS) {
		imageTiling[*image] = info->tiling;
	}
	return result;
}

VkResult VKAPI_CALL recordMemory(VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
	auto result = originalAllocateMemory(device, info, allocator, memory);
	if (result == VK_SUCCESS) {
		memoryType[*memory] = info->memoryTypeIndex;
	}
	return result;
}

VkResult VKAPI_CALL recordBind(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
	auto found = memoryType.find(memory);
	if (found != memoryType.end()) {
		imageMemoryType[image] = found->second;
	}
	return originalBindImageMemory(device, image, memory, offset);
}

template<typename Function, typename Hook>
bool hook(Function& function, Hook* replacement, Hook*& original) {
	if (!function.resolve()) {
		return false;
	}
	original = reinterpret_cast<Hook*>(function.pointer);
	function.pointer = reinterpret_cast<void*>(replacement);
	return true;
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
		if (!privateDevice
			|| !hook(Indium::DynamicVK::vkCreateImage, recordImage, originalCreateImage)
			|| !hook(Indium::DynamicVK::vkAllocateMemory, recordMemory, originalAllocateMemory)
			|| !hook(Indium::DynamicVK::vkBindImageMemory, recordBind, originalBindImageMemory)
			|| !Indium::DynamicVK::vkGetImageMemoryRequirements.resolve()) {
			return 3;
		}

		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		// a texture of `storage` with allowGPUOptimizedContents off, and whether its image is optimally tiled in the
		// memory type private storage gets
		auto unoptimized = [&](Indium::ResourceOptions storage, bool& placed) {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::BGRA8Unorm, size, size, false);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			descriptor.resourceOptions = storage;
			descriptor.allowGPUOptimizedContents = false;
			auto texture = device->newTexture(descriptor);
			placed = false;
			if (!texture) {
				return texture;
			}
			VkImage image = std::dynamic_pointer_cast<Indium::PrivateTexture>(texture)->image();
			VkMemoryRequirements requirements {};
			reinterpret_cast<PFN_vkGetImageMemoryRequirements>(Indium::DynamicVK::vkGetImageMemoryRequirements.pointer)(privateDevice->device(), image, &requirements);
			auto tiling = imageTiling.find(image);
			auto type = imageMemoryType.find(image);
			size_t privateType = privateDevice->findMemoryType(requirements.memoryTypeBits, Indium::StorageMode::Private, Indium::CPUCacheMode::DefaultCache);
			placed = tiling != imageTiling.end() && tiling->second == VK_IMAGE_TILING_OPTIMAL
				&& type != imageMemoryType.end() && type->second == privateType;
			return texture;
		};

		bool sharedPlaced = false, managedPlaced = false;
		auto first = unoptimized(Indium::ResourceOptions::StorageModeShared, sharedPlaced);
		auto second = unoptimized(Indium::ResourceOptions::StorageModeManaged, managedPlaced);
		report(first && sharedPlaced, "a shared texture without GPU-optimized contents is an optimal image in device memory");
		report(second && managedPlaced, "a managed texture without GPU-optimized contents is an optimal image in device memory");

		Indium::LibraryReflection reflection;
		reflection.functions["smallVertex"].functionType = Indium::FunctionType::Vertex;
		reflection.functions["redFragment"].functionType = Indium::FunctionType::Fragment;
		std::string error;
		auto library = device->newLibrary(graphics_spv, graphics_spv_len, reflection, &error);
		report(library != nullptr, "the module loads");
		// a texture with GPU-optimized contents, as the second color attachment
		auto optimizedDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::BGRA8Unorm, size, size, false);
		optimizedDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		optimizedDescriptor.resourceOptions = Indium::ResourceOptions::StorageModeManaged;
		auto optimized = device->newTexture(optimizedDescriptor);
		if (library && first && optimized) {
			// the fragment function writes color 0; color 1 is cleared and kept
			Indium::RenderPipelineDescriptor descriptor {};
			descriptor.vertexFunction = library->newFunction("smallVertex");
			descriptor.fragmentFunction = library->newFunction("redFragment");
			descriptor.colorAttachments.resize(2);
			descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::BGRA8Unorm;
			descriptor.colorAttachments[1].pixelFormat = Indium::PixelFormat::BGRA8Unorm;
			descriptor.colorAttachments[1].writeMask = Indium::ColorWriteMask::None;
			auto pipeline = device->newRenderPipelineState(descriptor);
			report(pipeline != nullptr, "the pipeline with two color attachments is made");

			Indium::RenderPassDescriptor pass {};
			pass.colorAttachments.resize(2);
			pass.colorAttachments[0].texture = first;
			pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
			pass.colorAttachments[1].texture = optimized;
			pass.colorAttachments[1].clearColor = Indium::ClearColor(0, 0, 1, 1);
			for (auto& attachment: pass.colorAttachments) {
				attachment.loadAction = Indium::LoadAction::Clear;
				attachment.storeAction = Indium::StoreAction::Store;
			}
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->renderCommandEncoder(pass);
			encoder->setRenderPipelineState(pipeline);
			encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();

			std::vector<uint32_t> pixels(size * size), kept(size * size);
			first->getBytes(Indium::Region::make2D(0, 0, size, size), 0, pixels.data(), size * 4);
			optimized->getBytes(Indium::Region::make2D(0, 0, size, size), 0, kept.data(), size * 4);
			report(pixels[(size / 2 - 1) * size + size / 2] == 0xFFFF0000u && pixels[0] == 0, "color 0 holds the triangle on the cleared texture");
			report(kept[(size / 2 - 1) * size + size / 2] == 0xFF0000FFu && kept[0] == 0xFF0000FFu, "color 1 holds its clear color");
		}

		if (first) {
			std::vector<uint32_t> written(size * size), read(size * size);
			for (size_t i = 0; i < written.size(); ++i) {
				written[i] = 0x01000193u * static_cast<uint32_t>(i + 1);
			}
			first->replaceRegion(Indium::Region::make2D(0, 0, size, size), 0, written.data(), size * 4);
			first->getBytes(Indium::Region::make2D(0, 0, size, size), 0, read.data(), size * 4);
			report(read == written, "getBytes gives back what replaceRegion wrote");
		}

		Indium::DynamicVK::vkCreateImage.pointer = reinterpret_cast<void*>(originalCreateImage);
		Indium::DynamicVK::vkAllocateMemory.pointer = reinterpret_cast<void*>(originalAllocateMemory);
		Indium::DynamicVK::vkBindImageMemory.pointer = reinterpret_cast<void*>(originalBindImageMemory);

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
