// Copyright (C) 2026 Darling Developers
//
// The public device accessors agree with what Vulkan reports for the same physical device, and a
// preferred device can be selected by index or by part of its name.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			return 0;
		}
		auto physicalDevice = std::static_pointer_cast<Indium::PrivateDevice>(device)->physicalDevice();

		VkPhysicalDeviceIDProperties idProperties {};
		idProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
		VkPhysicalDeviceProperties2 properties {};
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties.pNext = &idProperties;
		Indium::DynamicVK::vkGetPhysicalDeviceProperties2(physicalDevice, &properties);
		VkPhysicalDeviceMemoryProperties memory {};
		Indium::DynamicVK::vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memory);

		std::printf("     %s: vendor %04x device %04x type %d\n", device->name().c_str(), device->vendorID(), device->deviceID(), static_cast<int>(device->deviceType()));
		report(device->vendorID() == properties.properties.vendorID && device->deviceID() == properties.properties.deviceID, "vendor and device ID");
		report(properties.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU || device->deviceType() == Indium::DeviceType::CPU, "device type");

		auto uuid = device->deviceUUID();
		report(std::memcmp(uuid.data(), idProperties.deviceUUID, 16) == 0, "device UUID");

		auto heaps = device->memoryHeaps();
		bool heapsMatch = heaps.size() == memory.memoryHeapCount;
		for (size_t i = 0; heapsMatch && i < heaps.size(); ++i) {
			heapsMatch = heaps[i].size == memory.memoryHeaps[i].size &&
				heaps[i].deviceLocal == !!(memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
		}
		report(heapsMatch, "memory heaps");

		const uint32_t allTypes = (1u << memory.memoryTypeCount) - 1;
		auto shared = device->memoryTypeIndex(allTypes, Indium::StorageMode::Shared);
		report(shared && (memory.memoryTypes[*shared].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT), "shared storage uses host-visible memory");
		report(!device->memoryTypeIndex(0, Indium::StorageMode::Private), "no memory type when none is allowed");

		const auto renderable = properties.properties.limits.framebufferColorSampleCounts & properties.properties.limits.framebufferDepthSampleCounts;
		bool sampleCountsMatch = device->supportsTextureSampleCount(1) && !device->supportsTextureSampleCount(0) && !device->supportsTextureSampleCount(3);
		for (uint32_t count = 1; count <= 64; count *= 2) {
			sampleCountsMatch = sampleCountsMatch && device->supportsTextureSampleCount(count) == ((renderable & count) != 0);
		}
		report(sampleCountsMatch, "texture sample counts");

		const bool depth4Supported = (properties.properties.limits.framebufferDepthSampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0;
		const bool stencil4Supported = (properties.properties.limits.framebufferStencilSampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0;
		report(device->supportsPixelFormatMSAA(Indium::PixelFormat::Depth32Float, 1), "Depth32Float supports 1x MSAA");
		report(device->supportsPixelFormatMSAA(Indium::PixelFormat::Depth32Float, 4) == depth4Supported, "Depth32Float 4x MSAA matches depth limits");
		report(device->supportsPixelFormatMSAA(Indium::PixelFormat::X32_Stencil8, 4) == (depth4Supported && stencil4Supported), "X32_Stencil8 4x MSAA matches depth/stencil limits");
		report(!device->supportsPixelFormatMSAA(Indium::PixelFormat::BC1_RGBA, 4), "BC1_RGBA does not support 4x MSAA");

		auto checkTile = [&](Indium::TextureType type, Indium::PixelFormat fmt, const char* label, Indium::Size fallbackExpected) {
			auto got = device->sparseTileSize(type, fmt, 1, 65536);
			bool hasDriverSparse = false;
			Indium::Size driverGranularity { 0, 0, 0 };
			if (Indium::DynamicVK::vkGetPhysicalDeviceSparseImageFormatProperties.isAvailable()) {
				uint32_t propCount = 0;
				VkFormat vkFmt = VK_FORMAT_D32_SFLOAT;
				VkImageAspectFlags queryAspect = VK_IMAGE_ASPECT_COLOR_BIT;
				if (fmt == Indium::PixelFormat::RGBA8Unorm) {
					vkFmt = VK_FORMAT_R8G8B8A8_UNORM;
				} else if (fmt == Indium::PixelFormat::BC1_RGBA) {
					vkFmt = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
				} else if (fmt == Indium::PixelFormat::Depth32Float) {
					vkFmt = VK_FORMAT_D32_SFLOAT;
					queryAspect = VK_IMAGE_ASPECT_DEPTH_BIT;
				} else if (fmt == Indium::PixelFormat::Stencil8) {
					vkFmt = VK_FORMAT_S8_UINT;
					queryAspect = VK_IMAGE_ASPECT_STENCIL_BIT;
				} else if (fmt == Indium::PixelFormat::X32_Stencil8) {
					vkFmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
					queryAspect = VK_IMAGE_ASPECT_STENCIL_BIT;
				}
				VkImageUsageFlags usage = (queryAspect != VK_IMAGE_ASPECT_COLOR_BIT)
					? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
					: VK_IMAGE_USAGE_SAMPLED_BIT;
				Indium::DynamicVK::vkGetPhysicalDeviceSparseImageFormatProperties(physicalDevice, vkFmt, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, usage, VK_IMAGE_TILING_OPTIMAL, &propCount, nullptr);
				if (propCount > 0) {
					std::vector<VkSparseImageFormatProperties> props(propCount);
					Indium::DynamicVK::vkGetPhysicalDeviceSparseImageFormatProperties(physicalDevice, vkFmt, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, usage, VK_IMAGE_TILING_OPTIMAL, &propCount, props.data());
					const VkSparseImageFormatProperties* chosen = nullptr;
					for (uint32_t i = 0; i < propCount; ++i) {
						if ((props[i].aspectMask & queryAspect) != 0 && props[i].imageGranularity.width > 0) {
							chosen = &props[i];
							break;
						}
					}
					if (!chosen && propCount > 0 && props[0].imageGranularity.width > 0) {
						chosen = &props[0];
					}
					if (chosen) {
						hasDriverSparse = true;
						driverGranularity = { chosen->imageGranularity.width, chosen->imageGranularity.height, chosen->imageGranularity.depth };
					}
				}
			}
			Indium::Size expected = hasDriverSparse ? driverGranularity : fallbackExpected;
			report(got.width == expected.width && got.height == expected.height && got.depth == expected.depth, label);
		};
		checkTile(Indium::TextureType::e2D, Indium::PixelFormat::RGBA8Unorm, "sparseTileSize RGBA8Unorm 2D 64KB", { 128, 128, 1 });
		checkTile(Indium::TextureType::e2D, Indium::PixelFormat::BC1_RGBA, "sparseTileSize BC1_RGBA 2D 64KB", { 512, 256, 1 });
		checkTile(Indium::TextureType::e2D, Indium::PixelFormat::Depth32Float, "sparseTileSize Depth32Float 2D 64KB", { 128, 128, 1 });
		checkTile(Indium::TextureType::e2D, Indium::PixelFormat::Stencil8, "sparseTileSize Stencil8 2D 64KB", { 256, 256, 1 });
		checkTile(Indium::TextureType::e2D, Indium::PixelFormat::X32_Stencil8, "sparseTileSize X32_Stencil8 2D 64KB", { 128, 64, 1 });

		const auto& limits = properties.properties.limits;
		auto threads = device->maxThreadsPerThreadgroup();
		bool threadsMatch = true;
		size_t axes[3] = { threads.width, threads.height, threads.depth };
		for (int i = 0; i < 3; ++i) {
			threadsMatch = threadsMatch && axes[i] == std::min({ limits.maxComputeWorkGroupSize[i], limits.maxComputeWorkGroupInvocations, 1024u });
		}
		auto threadgroupMemory = device->maxThreadgroupMemoryLength();
		std::printf("     threads per threadgroup %zu x %zu x %zu, threadgroup memory %zu\n", threads.width, threads.height, threads.depth, threadgroupMemory);
		report(threadsMatch, "threads per threadgroup");
		report(threadgroupMemory == limits.maxComputeSharedMemorySize, "threadgroup memory length");

		auto all = Indium::copyAllDevices();
		report(!all.empty() && all.front() == device, "the default device comes first");
		report(Indium::createSystemDefaultDevice("0") == all.front() && Indium::createSystemDefaultDevice(std::to_string(all.size() - 1)) == all.back(), "a device chosen by index");

		auto name = device->name();
		std::string part = name.substr(name.size() / 3, std::max<size_t>(1, name.size() / 3));
		std::transform(part.begin(), part.end(), part.begin(), [](unsigned char c) { return std::toupper(c); });
		auto byName = Indium::createSystemDefaultDevice(part);
		report(byName && byName->name().size() && std::find(all.begin(), all.end(), byName) != all.end(), "a device chosen by part of its name");
		report(Indium::createSystemDefaultDevice("no such device, surely") == device && Indium::createSystemDefaultDevice("") == device && Indium::createSystemDefaultDevice("99999999999999999999999") == device, "an unmatched preference selects the default");
	}

	Indium::finit();

	return failures ? 1 : 0;
}
