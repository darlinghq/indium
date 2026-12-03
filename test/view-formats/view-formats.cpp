// Copyright (C) 2026 Darling Developers
//
// The VkImageFormatListCreateInfo of a MUTABLE_FORMAT image: viewFormatList() on fake devices. A driver that
// compresses or tiles an image by the formats it can be viewed as (turnip, for UBWC) reads that list, so it has
// to hold every format a view of the image can have on the device, and nothing the device cannot use.
//
// Fake devices, and where their tables come from:
//  - "hk" and "lvp": CAPTURED. The formats `vulkaninfo --show-formats` reports with no tiling features, on an
//    Apple M1 (Honeykrisp-derived driver, Mesa 26.3.0-devel) and on lavapipe, reduced to the formats Indium maps;
//    the ETC2 and ASTC families are all absent on lavapipe, BC is present on both;
//  - "tu", "radv", "v3dv": RECONSTRUCTED, not captured. Only the compressed-format families are modelled (BC:
//    turnip textureCompressionBC, true on a6xx and a7xx; ETC2 and ASTC: turnip true; radv on a discrete GPU: BC
//    only, which is an assumption; v3dv: ETC2 and ASTC but no BC, an assumption), because that is what differs
//    between devices among the formats of one texel size.
//  - a device either has VK_FORMAT_A8_UNORM_KHR (maintenance5) or stores A8Unorm as R8.

#include <indium/view-formats.private.hpp>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

using namespace Indium;

namespace {

unsigned failures = 0;

void expect(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

struct Device {
	const char* name;
	std::set<VkFormat> without;
	bool bc, etc2, astc;
	bool nativeA8;
};

bool inRange(VkFormat format, VkFormat first, VkFormat last) {
	return format >= first && format <= last;
}

bool supported(const Device& device, VkFormat format) {
	if (device.without.count(format)) {
		return false;
	}
	if (inRange(format, VK_FORMAT_BC1_RGB_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK)) {
		return device.bc;
	}
	if (inRange(format, VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_EAC_R11G11_SNORM_BLOCK)) {
		return device.etc2;
	}
	if (inRange(format, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_SRGB_BLOCK)
		|| inRange(format, VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK, VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK)) {
		return device.astc;
	}
	return true;
}

// what PrivateDevice::textureVkFormat and the format properties query give the callback of viewFormatList
std::optional<VkFormat> vkFormatOf(const Device& device, PixelFormat pixelFormat) {
	VkFormat format = VK_FORMAT_UNDEFINED;
	try {
		format = pixelFormat == PixelFormat::A8Unorm && device.nativeA8 ? VK_FORMAT_A8_UNORM_KHR : pixelFormatToVkFormat(pixelFormat);
	} catch (const BadEnumValue&) {
		return std::nullopt;
	}
	if (format == VK_FORMAT_UNDEFINED || !supported(device, format)) {
		return std::nullopt;
	}
	return format;
}

}

int main() {
	const Device devices[] = {
		{ "hk (captured)", {
			VK_FORMAT_A8_UNORM_KHR, VK_FORMAT_B8G8R8G8_422_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_G8B8G8R8_422_UNORM,
			VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT,
			VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32_UINT,
			VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8_UNORM,
		}, true, true, true, false },
		{ "lvp (captured)", {
			VK_FORMAT_A2R10G10B10_SINT_PACK32,
			VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT,
			VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8_UINT,
			VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8_SRGB, VK_FORMAT_R8_SRGB,
		}, true, false, false, true },
		{ "tu a6xx/a7xx (reconstructed)", {}, true, true, true, true },
		{ "radv, discrete (reconstructed)", {}, true, false, false, true },
		{ "v3dv (reconstructed)", {}, false, true, true, false },
	};

	for (const auto& device: devices) {
		std::string prefix = std::string(device.name) + ": ";
		auto lookup = [&](PixelFormat pixelFormat) { return vkFormatOf(device, pixelFormat); };
		unsigned checked = 0;
		bool allCovered = true, allOwnFirst = true, allSupported = true, allUnique = true;

		for (size_t value = 0; value <= maxPixelFormatValue; ++value) {
			auto image = static_cast<PixelFormat>(value);
			auto own = lookup(image);
			if (!own) {
				continue;
			}
			auto list = viewFormatList(image, lookup);
			++checked;

			allOwnFirst &= !list.empty() && list[0] == *own;
			allUnique &= std::set<VkFormat>(list.begin(), list.end()).size() == list.size();
			auto ownClass = vkFormatCompatClass(*own);
			bool allSameClass = true;
			for (auto format: list) {
				allSupported &= supported(device, format);
				allSameClass &= vkFormatCompatClass(format) == ownClass;
			}
			// completeness: every Vulkan-compatible view newTextureView() would accept is in the list
			for (size_t viewValue = 0; viewValue <= maxPixelFormatValue; ++viewValue) {
				auto view = static_cast<PixelFormat>(viewValue);
				bool compatible = false;
				try {
					compatible = pixelFormatsViewCompatible(image, view);
				} catch (const BadEnumValue&) {
				}
				auto viewFormat = lookup(view);
				if (compatible && viewFormat && vkFormatCompatClass(*viewFormat) == ownClass) {
					allCovered &= std::find(list.begin(), list.end(), *viewFormat) != list.end();
				}
			}
			allSupported &= allSameClass;
		}
		expect(checked > 20, prefix + "checked " + std::to_string(checked) + " image formats");
		expect(allOwnFirst, prefix + "the image's own format comes first");
		expect(allUnique, prefix + "no format twice");
		expect(allSupported, prefix + "only Vulkan-compatible formats the device can use");
		expect(allCovered, prefix + "every Vulkan-compatible view format newTextureView accepts is listed");

		auto has = [&](PixelFormat image, VkFormat format) {
			auto list = viewFormatList(image, lookup);
			return std::find(list.begin(), list.end(), format) != list.end();
		};
		// the sRGB and swapped-channel views an application makes of an 8-bit RGBA texture
		expect(has(PixelFormat::RGBA8Unorm, VK_FORMAT_R8G8B8A8_SRGB), prefix + "RGBA8 lists its sRGB format");
		expect(has(PixelFormat::RGBA8Unorm, VK_FORMAT_B8G8R8A8_UNORM), prefix + "RGBA8 lists BGRA8");
		// a view has the texel size of the image, and a compressed one the block size
		expect(!has(PixelFormat::RGBA8Unorm, VK_FORMAT_R8_UNORM), prefix + "RGBA8 does not list R8");
		expect(!has(PixelFormat::RGBA8Unorm, VK_FORMAT_BC1_RGBA_UNORM_BLOCK), prefix + "RGBA8 does not list BC1");
		if (device.bc) {
			expect(has(PixelFormat::BC1_RGBA, VK_FORMAT_BC1_RGBA_SRGB_BLOCK), prefix + "BC1 lists its sRGB format");
			expect(!has(PixelFormat::BC1_RGBA, VK_FORMAT_R8G8B8A8_UNORM), prefix + "BC1 does not list RGBA8");
			expect(!has(PixelFormat::BC1_RGBA, VK_FORMAT_BC4_UNORM_BLOCK), prefix + "BC1 does not cross-list BC4");
			expect(!has(PixelFormat::BC1_RGBA, VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK), prefix + "BC1 does not cross-list ETC2");
			expect(!has(PixelFormat::BC7_RGBAUnorm, VK_FORMAT_BC3_UNORM_BLOCK), prefix + "BC7 does not cross-list BC3");
			expect(!has(PixelFormat::BC7_RGBAUnorm, VK_FORMAT_ASTC_4x4_UNORM_BLOCK), prefix + "BC7 does not cross-list ASTC 4x4");
		}
		// 4:2:2 formats are distinct Vulkan compatibility classes
		if (lookup(PixelFormat::GBGR422) && lookup(PixelFormat::BGRG422)) {
			expect(!has(PixelFormat::GBGR422, VK_FORMAT_B8G8R8G8_422_UNORM), prefix + "GBGR422 does not cross-list BGRG422");
		}
		// A8Unorm is its own 8-bit-alpha class on native A8 devices (incompatible with R8), or R8 when emulated
		auto a8 = viewFormatList(PixelFormat::A8Unorm, lookup);
		expect(!a8.empty() && a8[0] == (device.nativeA8 ? VK_FORMAT_A8_UNORM_KHR : VK_FORMAT_R8_UNORM), prefix + "A8Unorm lists its own storage format first");
		if (device.nativeA8) {
			expect(!has(PixelFormat::A8Unorm, VK_FORMAT_R8_UNORM), prefix + "native A8Unorm does not list R8");
			expect(!has(PixelFormat::R8Unorm, VK_FORMAT_A8_UNORM_KHR), prefix + "R8Unorm does not list native A8_UNORM_KHR");
		} else {
			expect(std::count(a8.begin(), a8.end(), VK_FORMAT_R8_UNORM) == 1, prefix + "emulated A8 and R8 share one entry");
		}
	}

	return failures ? 1 : 0;
}
