// Copyright (C) 2026 Darling Developers
//
// The public device accessors agree with what Vulkan reports for the same physical device, and a
// preferred device can be selected by index or by part of its name.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/sparse-tile.private.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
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

		VkFormatProperties3 r32Features { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
		VkFormatProperties2 r32Properties { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &r32Features };
		Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties2(physicalDevice, VK_FORMAT_R32_SFLOAT, &r32Properties);
		constexpr auto r32ReadWrite = VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT
			| VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
		const auto reported = device->pixelFormatCapabilities(Indium::PixelFormat::R32Float);
		report(!!(reported & Indium::PixelFormatCapability::ReadWrite) ==
			((r32Features.optimalTilingFeatures & r32ReadWrite) == r32ReadWrite),
			"R32Float read-write support matches Vulkan format features");

		// The conversions the device's answer goes through, with the expected values written out (not computed the
		// way the code does), so that they are checked where the device reports no sparse properties too.
		{
			using Indium::PixelFormat;
			using Indium::TextureType;
			auto blockIs = [](PixelFormat fmt, uint32_t w, uint32_t h, size_t bytes) {
				auto block = Indium::sparseTileBlock(fmt);
				return block.width == w && block.height == h && block.bytes == bytes;
			};
			report(blockIs(PixelFormat::RGBA8Unorm, 1, 1, 4) && blockIs(PixelFormat::BC1_RGBA, 4, 4, 8) &&
					blockIs(PixelFormat::BC7_RGBAUnorm, 4, 4, 16) && blockIs(PixelFormat::ASTC_8x8_LDR, 8, 8, 16),
				"a sparse tile counts color texels and compressed blocks");
			report(blockIs(PixelFormat::Stencil8, 1, 1, 1) && blockIs(PixelFormat::X32_Stencil8, 1, 1, 1) &&
					blockIs(PixelFormat::Depth32Float, 1, 1, 4) && blockIs(PixelFormat::Depth16Unorm, 1, 1, 2) &&
					blockIs(PixelFormat::Depth32Float_Stencil8, 1, 1, 4),
				"a sparse tile counts the plane of a depth or stencil format");

			auto sizeIs = [](Indium::Size got, size_t w, size_t h, size_t d) {
				return got.width == w && got.height == h && got.depth == d;
			};
			const size_t tile = 65536;
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::RGBA8Unorm), 1, tile), 128, 128, 1),
				"the computed tile of RGBA8Unorm 2D is 128x128");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::RGBA8Unorm), 4, tile), 64, 64, 1),
				"the computed tile of RGBA8Unorm 2D at 4 samples is 64x64");
			// QUIRK pinned here: a 3D texture's tile is a 2D tile one slice deep (see sparseTileSizeFromBytes)
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e3D, Indium::sparseTileBlock(PixelFormat::RGBA8Unorm), 1, tile), 128, 128, 1),
				"the tile of a 3D texture is one slice deep");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e1D, Indium::sparseTileBlock(PixelFormat::RGBA8Unorm), 1, tile), 16384, 1, 1),
				"the computed tile of RGBA8Unorm 1D is 16384x1");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::BC1_RGBA), 1, tile), 512, 256, 1),
				"the computed tile of BC1_RGBA 2D is 512x256");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::Depth16Unorm), 1, tile), 256, 128, 1),
				"the computed tile of Depth16Unorm 2D is 256x128");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::Depth32Float_Stencil8), 1, tile), 128, 128, 1),
				"the computed tile of Depth32Float_Stencil8 2D is that of its depth plane");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::X32_Stencil8), 1, tile), 256, 256, 1),
				"the computed tile of X32_Stencil8 2D is that of its stencil plane");
			report(sizeIs(Indium::sparseTileSizeFromBytes(TextureType::e2D, Indium::sparseTileBlock(PixelFormat::Invalid), 1, tile), 0, 0, 0),
				"a format of no known size has no computed tile");
		}

		const bool depth4Supported = (properties.properties.limits.framebufferDepthSampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0;
		const bool stencil4Supported = (properties.properties.limits.framebufferStencilSampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0;
		report(device->supportsPixelFormatMSAA(Indium::PixelFormat::Depth32Float, 1), "Depth32Float supports 1x MSAA");
		report(device->supportsPixelFormatMSAA(Indium::PixelFormat::Depth32Float, 4) == depth4Supported, "Depth32Float 4x MSAA matches depth limits");
		report(device->supportsPixelFormatMSAA(Indium::PixelFormat::X32_Stencil8, 4) == (depth4Supported && stencil4Supported), "X32_Stencil8 4x MSAA matches depth/stencil limits");
		report(!device->supportsPixelFormatMSAA(Indium::PixelFormat::BC1_RGBA, 4), "BC1_RGBA does not support 4x MSAA");

		// The tile of a sparse texture is a function of the format's block size, the sample count and the page, whatever the
		// device's own sparse granularity is. Expected values are what an Apple M2 (macOS 27.0.1) answers for
		// sparseTileSizeWithTextureType:pixelFormat:sampleCount:sparsePageSize: with the 16 KB and 64 KB pages
		// (mac-probes p1_sparse): the plane that decides a combined depth-stencil format's tile is the depth plane, a
		// compressed format counts blocks, a stencil view and Stencil8 are 1 byte a texel.
		{
			using Indium::PixelFormat;
			using Indium::TextureType;
			auto sizeIs = [](Indium::Size got, size_t w, size_t h, size_t d) {
				return got.width == w && got.height == h && got.depth == d;
			};
			struct Tile { TextureType type; PixelFormat format; uint32_t samples; size_t page; size_t w, h, d; const char* name; };
			const Tile tiles[] = {
				{ TextureType::e2D, PixelFormat::R8Unorm, 1, 16384, 128, 128, 1, "R8Unorm 16 KB" },
				{ TextureType::e2D, PixelFormat::A8Unorm, 1, 65536, 256, 256, 1, "A8Unorm 64 KB" },
				{ TextureType::e2D, PixelFormat::RGBA8Unorm, 1, 16384, 64, 64, 1, "RGBA8Unorm 16 KB" },
				{ TextureType::e2D, PixelFormat::RGBA8Unorm, 1, 65536, 128, 128, 1, "RGBA8Unorm 64 KB" },
				{ TextureType::e2D, PixelFormat::RGBA8Unorm, 4, 65536, 64, 64, 1, "RGBA8Unorm 4 samples 64 KB" },
				{ TextureType::e2DMultisample, PixelFormat::RGBA8Unorm, 2, 16384, 64, 32, 1, "RGBA8Unorm 2 samples 16 KB" },
				{ TextureType::e2D, PixelFormat::RGBA16Float, 1, 65536, 128, 64, 1, "RGBA16Float 64 KB" },
				{ TextureType::e2D, PixelFormat::RGBA32Float, 1, 65536, 64, 64, 1, "RGBA32Float 64 KB" },
				{ TextureType::e2D, PixelFormat::Depth16Unorm, 1, 65536, 256, 128, 1, "Depth16Unorm 64 KB" },
				{ TextureType::e2D, PixelFormat::Depth32Float, 1, 16384, 64, 64, 1, "Depth32Float 16 KB" },
				{ TextureType::e2D, PixelFormat::Depth32Float, 1, 65536, 128, 128, 1, "Depth32Float 64 KB" },
				{ TextureType::e2D, PixelFormat::Stencil8, 1, 65536, 256, 256, 1, "Stencil8 64 KB" },
				{ TextureType::e2D, PixelFormat::Depth32Float_Stencil8, 1, 16384, 64, 64, 1, "Depth32Float_Stencil8 16 KB is the depth plane's" },
				{ TextureType::e2D, PixelFormat::Depth32Float_Stencil8, 1, 65536, 128, 128, 1, "Depth32Float_Stencil8 64 KB is the depth plane's" },
				{ TextureType::e2D, PixelFormat::X32_Stencil8, 1, 16384, 128, 128, 1, "X32_Stencil8 16 KB is the stencil plane's" },
				{ TextureType::e2D, PixelFormat::X32_Stencil8, 1, 65536, 256, 256, 1, "X32_Stencil8 64 KB is the stencil plane's" },
				{ TextureType::e2DMultisample, PixelFormat::Depth32Float_Stencil8, 4, 65536, 64, 64, 1, "Depth32Float_Stencil8 4 samples 64 KB" },
				{ TextureType::e2D, PixelFormat::BC1_RGBA, 1, 16384, 256, 128, 1, "BC1_RGBA 16 KB" },
				{ TextureType::e2D, PixelFormat::BC1_RGBA, 1, 65536, 512, 256, 1, "BC1_RGBA 64 KB" },
				{ TextureType::e2D, PixelFormat::BC7_RGBAUnorm, 1, 65536, 256, 256, 1, "BC7_RGBAUnorm 64 KB" },
				{ TextureType::e2D, PixelFormat::ETC2_RGB8, 1, 65536, 512, 256, 1, "ETC2_RGB8 64 KB" },
				{ TextureType::e2D, PixelFormat::EAC_R11Unorm, 1, 65536, 512, 256, 1, "EAC_R11Unorm 64 KB" },
				{ TextureType::e2D, PixelFormat::ASTC_4x4_LDR, 1, 65536, 256, 256, 1, "ASTC_4x4_LDR 64 KB" },
				{ TextureType::e2D, PixelFormat::ASTC_8x8_LDR, 1, 65536, 512, 512, 1, "ASTC_8x8_LDR 64 KB" },
				{ TextureType::e2D, PixelFormat::PVRTC_RGBA_4BPP, 1, 16384, 256, 128, 1, "PVRTC_RGBA_4BPP 16 KB" },
				{ TextureType::e2D, PixelFormat::PVRTC_RGBA_4BPP, 1, 65536, 512, 256, 1, "PVRTC_RGBA_4BPP 64 KB" },
				{ TextureType::e3D, PixelFormat::RGBA8Unorm, 1, 16384, 64, 64, 1, "RGBA8Unorm 3D 16 KB" },
				{ TextureType::e3D, PixelFormat::BC1_RGBA, 1, 65536, 512, 256, 1, "BC1_RGBA 3D 64 KB" },
			};
			for (const auto& t : tiles) {
				auto got = device->sparseTileSize(t.type, t.format, t.samples, t.page);
				report(got.width == t.w && got.height == t.h && got.depth == t.d, (std::string("sparseTileSize ") + t.name).c_str());
			}
			report(sizeIs(device->sparseTileSize(TextureType::e2D, PixelFormat::Invalid, 1, 65536), 0, 0, 0), "an invalid format has no sparse tile");
			report(sizeIs(device->sparseTileSize(TextureType::e2D, PixelFormat::RGBA8Unorm, 3, 65536), 0, 0, 0), "a sample count that is not a power of two has no sparse tile");
		}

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
