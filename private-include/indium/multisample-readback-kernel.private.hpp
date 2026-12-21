// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/base.hpp>
#include <indium/dynamic-vk.hpp>

#include <vulkan/vulkan.h>

namespace Indium {
	class PrivateDevice;

	/**
	 * The compute pass behind getBytes on a multisample depth texture. A multisample image can be neither mapped
	 * nor copied to a buffer, so the pass fetches every sample of a region into a storage buffer, as floats: the
	 * samples of a pixel adjacent, pixel after pixel, row after row, with no padding (what Metal's getBytes gives,
	 * see the QUIRK in ConcreteTexture::downloadRegion). It is plain Vulkan, with a descriptor set per use that the
	 * caller allocates, so that it can run inside any command buffer.
	 */
	class MultisampleReadbackKernel {
		INDIUM_PREVENT_COPY(MultisampleReadbackKernel);

	private:
		VkDevice _device;
		VkDescriptorSetLayout _setLayout = VK_NULL_HANDLE;
		VkPipelineLayout _pipelineLayout = VK_NULL_HANDLE;
		VkShaderModule _module = VK_NULL_HANDLE;
		VkPipeline _pipeline = VK_NULL_HANDLE;

	public:
		explicit MultisampleReadbackKernel(PrivateDevice& device);
		~MultisampleReadbackKernel();

		VkDescriptorSetLayout setLayout() const { return _setLayout; }

		/**
		 * Records the pass over the `width` by `height` pixels of `view` (a depth-only view of a multisample
		 * image in the general layout) from (`x`, `y`) on, into `buffer` from `bufferOffset` on, which holds
		 * width * height * sampleCount floats. `set` is a descriptor set of setLayout(), which is written here.
		 * The caller orders the pass against the work before and after it.
		 */
		void record(VkCommandBuffer commandBuffer, VkDescriptorSet set, VkImageView view, VkBuffer buffer, VkDeviceSize bufferOffset,
			uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t sampleCount);
	};
};
