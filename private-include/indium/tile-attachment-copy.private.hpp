// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/texture.private.hpp>

#include <stdexcept>
#include <string>

namespace Indium {
	inline const char* missingTileStorageFeature(VkFormatFeatureFlags2 missing) {
		if (missing & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) return "VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT";
		if (missing & VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT) return "VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT";
		if (missing & VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT) return "VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT";
		return nullptr;
	}

	inline std::shared_ptr<PrivateTexture> newTileAttachmentScratch(PrivateDevice& device, PrivateTexture& attachment, VkFormatFeatureFlags2 required) {
		constexpr auto transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		if ((attachment.imageUsage() & transfer) != transfer) {
			throw std::invalid_argument("Tile attachment copy requires VK_IMAGE_USAGE_TRANSFER_SRC_BIT and VK_IMAGE_USAGE_TRANSFER_DST_BIT");
		}
		// Keep the attachment's format so each shader store has the original rounding and channel layout.
		auto descriptor = TextureDescriptor::texture2DDescriptor(attachment.pixelFormat(), attachment.width(), attachment.height(), false);
		descriptor.usage = TextureUsage::RenderTarget;
		descriptor.resourceOptions = ResourceOptions::StorageModePrivate;
		auto scratch = std::static_pointer_cast<PrivateTexture>(device.newTexture(descriptor));
		auto missing = (scratch->imageUsage() & VK_IMAGE_USAGE_STORAGE_BIT)
			? required & ~scratch->storageImageFormatFeatures() : VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;
		if (auto feature = missingTileStorageFeature(missing)) {
			throw std::invalid_argument(std::string("Tile attachment scratch requires ") + feature);
		}
		return scratch;
	}

	inline void copyTileAttachment(VkCommandBuffer commandBuffer, PrivateTexture& source, PrivateTexture& destination) {
		// The sRGB storage sibling has the same texel layout. A copy preserves the encoded bytes.
		VkImageCopy region {};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, static_cast<uint32_t>(source.imageBaseLevel()), static_cast<uint32_t>(source.imageBaseLayer()), 1 };
		region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, static_cast<uint32_t>(destination.imageBaseLevel()), static_cast<uint32_t>(destination.imageBaseLayer()), 1 };
		region.extent = { static_cast<uint32_t>(source.width()), static_cast<uint32_t>(source.height()), 1 };
		DynamicVK::vkCmdCopyImage(commandBuffer, source.image(), source.imageLayout(), destination.image(), destination.imageLayout(), 1, &region);
	}

	inline void tileAttachmentCopyBarrier(VkCommandBuffer commandBuffer, VkPipelineStageFlags sourceStage,
		VkPipelineStageFlags destinationStage, VkAccessFlags sourceAccess, VkAccessFlags destinationAccess) {
		VkMemoryBarrier barrier {};
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = sourceAccess;
		barrier.dstAccessMask = destinationAccess;
		DynamicVK::vkCmdPipelineBarrier(commandBuffer, sourceStage, destinationStage, 0, 1, &barrier, 0, nullptr, 0, nullptr);
	}
}
