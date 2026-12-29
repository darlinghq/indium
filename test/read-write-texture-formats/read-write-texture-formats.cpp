// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <cstdio>

namespace {
	PFN_vkGetPhysicalDeviceFormatProperties2 getProperties;
	VkFormatFeatureFlags2 missing;

	void VKAPI_CALL withMissingFeature(VkPhysicalDevice device, VkFormat format, VkFormatProperties2* properties)
	{
		getProperties(device, format, properties);
		if (format == VK_FORMAT_R32_SFLOAT && properties->pNext) {
			auto flags = static_cast<VkFormatProperties3*>(properties->pNext);
			flags->optimalTilingFeatures &= ~missing;
		}
	}

	int run()
	{
		using namespace Indium;
		auto device = std::dynamic_pointer_cast<PrivateDevice>(createSystemDefaultDevice());
		if (!device) {
			std::puts("FAIL no Vulkan device");
			return 1;
		}

		const struct { PixelFormat metal; VkFormat vulkan; } formats[] = {
			{ PixelFormat::R32Float, VK_FORMAT_R32_SFLOAT },
			{ PixelFormat::R32Uint, VK_FORMAT_R32_UINT },
			{ PixelFormat::R32Sint, VK_FORMAT_R32_SINT },
			{ PixelFormat::RGBA32Float, VK_FORMAT_R32G32B32A32_SFLOAT },
			{ PixelFormat::RGBA32Uint, VK_FORMAT_R32G32B32A32_UINT },
			{ PixelFormat::RGBA32Sint, VK_FORMAT_R32G32B32A32_SINT },
			{ PixelFormat::RGBA16Float, VK_FORMAT_R16G16B16A16_SFLOAT },
			{ PixelFormat::RGBA16Uint, VK_FORMAT_R16G16B16A16_UINT },
			{ PixelFormat::RGBA16Sint, VK_FORMAT_R16G16B16A16_SINT },
			{ PixelFormat::RGBA8Unorm, VK_FORMAT_R8G8B8A8_UNORM },
			{ PixelFormat::RGBA8Uint, VK_FORMAT_R8G8B8A8_UINT },
			{ PixelFormat::RGBA8Sint, VK_FORMAT_R8G8B8A8_SINT },
			{ PixelFormat::R16Float, VK_FORMAT_R16_SFLOAT },
			{ PixelFormat::R16Uint, VK_FORMAT_R16_UINT },
			{ PixelFormat::R16Sint, VK_FORMAT_R16_SINT },
			{ PixelFormat::R8Unorm, VK_FORMAT_R8_UNORM },
			{ PixelFormat::R8Uint, VK_FORMAT_R8_UINT },
			{ PixelFormat::R8Sint, VK_FORMAT_R8_SINT },
		};
		constexpr VkFormatFeatureFlags2 required = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |
			VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
		unsigned failures = 0;
		unsigned supported = 0;
		for (auto format : formats) {
			VkFormatProperties3 flags { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
			VkFormatProperties2 properties { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &flags };
			DynamicVK::vkGetPhysicalDeviceFormatProperties2(device->physicalDevice(), format.vulkan, &properties);
			const bool expected = (flags.optimalTilingFeatures & required) == required;
			supported += expected;
			if (device->supportsPixelFormatReadWrite(format.metal) != expected) {
				std::printf("FAIL Vulkan format %d reports the wrong support\n", format.vulkan);
				++failures;
			}
		}

		auto& query = DynamicVK::vkGetPhysicalDeviceFormatProperties2;
		getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties2>(query.pointer);
		query.pointer = reinterpret_cast<void*>(withMissingFeature);
		for (auto flag : { VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT, VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT,
		                   VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT }) {
			missing = flag;
			if (device->supportsPixelFormatReadWrite(PixelFormat::R32Float)) {
				std::printf("FAIL accepted R32Float with missing Vulkan format flag %#llx\n",
				            static_cast<unsigned long long>(flag));
				++failures;
			}
		}
		query.pointer = reinterpret_cast<void*>(getProperties);
		std::printf("%s all format queries match Vulkan, %u of 18 formats supported\n",
		            failures ? "FAIL" : "PASS", supported);
		return failures != 0;
	}
}

int main()
{
	Indium::init();
	const int result = run();
	Indium::finit();
	return result;
}
