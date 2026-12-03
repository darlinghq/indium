#pragma once

#include <indium/types.private.hpp>

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace Indium {
	// The largest PixelFormat value there is (BGR10_XR_sRGB).
	static constexpr size_t maxPixelFormatValue = 555;

	// Vulkan format compatibility class (Vulkan 1.3 spec, Format Compatibility Classes).
	// Uncompressed color formats of the same texel size share Uncompressed (except A8_UNORM_KHR and
	// 4:2:2 packed formats, which are each their own class). Each compressed family and ASTC block
	// size is its own class so VUID-VkImageCreateInfo-pNext-06722 is always satisfied.
	enum class VkFormatCompatClass {
		Uncompressed,
		A8,
		G8B8G8R8_422,
		B8G8R8G8_422,
		BC1_RGBA,
		BC2,
		BC3,
		BC4,
		BC5,
		BC6H,
		BC7,
		PVRTC1_2BPP,
		PVRTC1_4BPP,
		PVRTC2_2BPP,
		PVRTC2_4BPP,
		EAC_R11,
		EAC_RG11,
		ETC2_RGB,
		ETC2_RGBA1,
		ETC2_RGBA8,
		ASTC_4x4,
		ASTC_5x4,
		ASTC_5x5,
		ASTC_6x5,
		ASTC_6x6,
		ASTC_8x5,
		ASTC_8x6,
		ASTC_8x8,
		ASTC_10x5,
		ASTC_10x6,
		ASTC_10x8,
		ASTC_10x10,
		ASTC_12x10,
		ASTC_12x12,
	};

	static constexpr VkFormatCompatClass vkFormatCompatClass(VkFormat format) {
		switch (format) {
			case VK_FORMAT_A8_UNORM_KHR: return VkFormatCompatClass::A8;
			case VK_FORMAT_G8B8G8R8_422_UNORM: return VkFormatCompatClass::G8B8G8R8_422;
			case VK_FORMAT_B8G8R8G8_422_UNORM: return VkFormatCompatClass::B8G8R8G8_422;
			case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
			case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return VkFormatCompatClass::BC1_RGBA;
			case VK_FORMAT_BC2_UNORM_BLOCK:
			case VK_FORMAT_BC2_SRGB_BLOCK: return VkFormatCompatClass::BC2;
			case VK_FORMAT_BC3_UNORM_BLOCK:
			case VK_FORMAT_BC3_SRGB_BLOCK: return VkFormatCompatClass::BC3;
			case VK_FORMAT_BC4_UNORM_BLOCK:
			case VK_FORMAT_BC4_SNORM_BLOCK: return VkFormatCompatClass::BC4;
			case VK_FORMAT_BC5_UNORM_BLOCK:
			case VK_FORMAT_BC5_SNORM_BLOCK: return VkFormatCompatClass::BC5;
			case VK_FORMAT_BC6H_UFLOAT_BLOCK:
			case VK_FORMAT_BC6H_SFLOAT_BLOCK: return VkFormatCompatClass::BC6H;
			case VK_FORMAT_BC7_UNORM_BLOCK:
			case VK_FORMAT_BC7_SRGB_BLOCK: return VkFormatCompatClass::BC7;
			case VK_FORMAT_PVRTC1_2BPP_UNORM_BLOCK_IMG:
			case VK_FORMAT_PVRTC1_2BPP_SRGB_BLOCK_IMG: return VkFormatCompatClass::PVRTC1_2BPP;
			case VK_FORMAT_PVRTC1_4BPP_UNORM_BLOCK_IMG:
			case VK_FORMAT_PVRTC1_4BPP_SRGB_BLOCK_IMG: return VkFormatCompatClass::PVRTC1_4BPP;
			case VK_FORMAT_PVRTC2_2BPP_UNORM_BLOCK_IMG:
			case VK_FORMAT_PVRTC2_2BPP_SRGB_BLOCK_IMG: return VkFormatCompatClass::PVRTC2_2BPP;
			case VK_FORMAT_PVRTC2_4BPP_UNORM_BLOCK_IMG:
			case VK_FORMAT_PVRTC2_4BPP_SRGB_BLOCK_IMG: return VkFormatCompatClass::PVRTC2_4BPP;
			case VK_FORMAT_EAC_R11_UNORM_BLOCK:
			case VK_FORMAT_EAC_R11_SNORM_BLOCK: return VkFormatCompatClass::EAC_R11;
			case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
			case VK_FORMAT_EAC_R11G11_SNORM_BLOCK: return VkFormatCompatClass::EAC_RG11;
			case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
			case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK: return VkFormatCompatClass::ETC2_RGB;
			case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
			case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK: return VkFormatCompatClass::ETC2_RGBA1;
			case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
			case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK: return VkFormatCompatClass::ETC2_RGBA8;
			case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:
			case VK_FORMAT_ASTC_4x4_SRGB_BLOCK:
			case VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_4x4;
			case VK_FORMAT_ASTC_5x4_UNORM_BLOCK:
			case VK_FORMAT_ASTC_5x4_SRGB_BLOCK:
			case VK_FORMAT_ASTC_5x4_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_5x4;
			case VK_FORMAT_ASTC_5x5_UNORM_BLOCK:
			case VK_FORMAT_ASTC_5x5_SRGB_BLOCK:
			case VK_FORMAT_ASTC_5x5_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_5x5;
			case VK_FORMAT_ASTC_6x5_UNORM_BLOCK:
			case VK_FORMAT_ASTC_6x5_SRGB_BLOCK:
			case VK_FORMAT_ASTC_6x5_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_6x5;
			case VK_FORMAT_ASTC_6x6_UNORM_BLOCK:
			case VK_FORMAT_ASTC_6x6_SRGB_BLOCK:
			case VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_6x6;
			case VK_FORMAT_ASTC_8x5_UNORM_BLOCK:
			case VK_FORMAT_ASTC_8x5_SRGB_BLOCK:
			case VK_FORMAT_ASTC_8x5_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_8x5;
			case VK_FORMAT_ASTC_8x6_UNORM_BLOCK:
			case VK_FORMAT_ASTC_8x6_SRGB_BLOCK:
			case VK_FORMAT_ASTC_8x6_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_8x6;
			case VK_FORMAT_ASTC_8x8_UNORM_BLOCK:
			case VK_FORMAT_ASTC_8x8_SRGB_BLOCK:
			case VK_FORMAT_ASTC_8x8_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_8x8;
			case VK_FORMAT_ASTC_10x5_UNORM_BLOCK:
			case VK_FORMAT_ASTC_10x5_SRGB_BLOCK:
			case VK_FORMAT_ASTC_10x5_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_10x5;
			case VK_FORMAT_ASTC_10x6_UNORM_BLOCK:
			case VK_FORMAT_ASTC_10x6_SRGB_BLOCK:
			case VK_FORMAT_ASTC_10x6_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_10x6;
			case VK_FORMAT_ASTC_10x8_UNORM_BLOCK:
			case VK_FORMAT_ASTC_10x8_SRGB_BLOCK:
			case VK_FORMAT_ASTC_10x8_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_10x8;
			case VK_FORMAT_ASTC_10x10_UNORM_BLOCK:
			case VK_FORMAT_ASTC_10x10_SRGB_BLOCK:
			case VK_FORMAT_ASTC_10x10_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_10x10;
			case VK_FORMAT_ASTC_12x10_UNORM_BLOCK:
			case VK_FORMAT_ASTC_12x10_SRGB_BLOCK:
			case VK_FORMAT_ASTC_12x10_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_12x10;
			case VK_FORMAT_ASTC_12x12_UNORM_BLOCK:
			case VK_FORMAT_ASTC_12x12_SRGB_BLOCK:
			case VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK: return VkFormatCompatClass::ASTC_12x12;
			default: return VkFormatCompatClass::Uncompressed;
		}
	}

	// The VkFormats a texture made as `image` may be viewed as (both Metal pixelFormatsViewCompatible and
	// the same Vulkan format compatibility class), for the VkImageFormatListCreateInfo of a MUTABLE_FORMAT
	// image: the image's own format first, then each other compatible format the device supports, once.
	inline std::vector<VkFormat> viewFormatList(PixelFormat image, const std::function<std::optional<VkFormat>(PixelFormat)>& vkFormatOf) {
		std::vector<VkFormat> formats;
		auto add = [&](VkFormat format) {
			if (std::find(formats.begin(), formats.end(), format) == formats.end()) {
				formats.push_back(format);
			}
		};
		auto own = vkFormatOf(image);
		if (!own) {
			return formats;
		}
		add(*own);
		auto ownClass = vkFormatCompatClass(*own);
		for (size_t value = 0; value <= maxPixelFormatValue; ++value) {
			auto view = static_cast<PixelFormat>(value);
			try {
				if (view == image || !pixelFormatsViewCompatible(image, view)) {
					continue;
				}
				if (auto format = vkFormatOf(view)) {
					if (vkFormatCompatClass(*format) == ownClass) {
						add(*format);
					}
				}
			} catch (const BadEnumValue&) {
				// not a pixel format
			}
		}
		return formats;
	}
};
