// SPDX-FileCopyrightText: 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <vulkan/vulkan.h>

namespace Indium {
	// The range and layout must agree on both sides. Each device uses its own VkImage
	// bound to the shared allocation. The release submission must signal completion
	// before the receiver executes the matching acquire. Record these only at actual
	// handoff points between devices with matching device and driver UUIDs.
	struct ExternalImageOwnership {
		VkImageSubresourceRange range;
		VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;

		VkImageMemoryBarrier2 release(VkImage image, uint32_t ownerFamily,
		                            VkPipelineStageFlags2 previousStages, VkAccessFlags2 previousAccess) const noexcept {
			VkImageMemoryBarrier2 barrier {};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
			barrier.srcStageMask = previousStages;
			barrier.srcAccessMask = previousAccess;
			barrier.oldLayout = layout;
			barrier.newLayout = layout;
			barrier.srcQueueFamilyIndex = ownerFamily;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
			barrier.image = image;
			barrier.subresourceRange = range;
			return barrier;
		}

		VkImageMemoryBarrier2 acquire(VkImage image, uint32_t receiverFamily,
		                            VkPipelineStageFlags2 nextStages, VkAccessFlags2 nextAccess) const noexcept {
			VkImageMemoryBarrier2 barrier {};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
			barrier.dstStageMask = nextStages;
			barrier.dstAccessMask = nextAccess;
			barrier.oldLayout = layout;
			barrier.newLayout = layout;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
			barrier.dstQueueFamilyIndex = receiverFamily;
			barrier.image = image;
			barrier.subresourceRange = range;
			return barrier;
		}
	};
}
