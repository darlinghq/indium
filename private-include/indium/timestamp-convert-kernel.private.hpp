// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/base.hpp>
#include <indium/dynamic-vk.hpp>

#include <vulkan/vulkan.h>

#include <cstdint>

namespace Indium {
	class PrivateDevice;

	/**
	 * The compute pass behind resolving timestamp counters into a buffer on a device whose tick is not a
	 * nanosecond (vkCmdCopyQueryPoolResults gives ticks). It reads and writes through buffer device addresses,
	 * so it needs no descriptor set.
	 */
	class TimestampConvertKernel {
		INDIUM_PREVENT_COPY(TimestampConvertKernel);

	private:
		VkDevice _device;
		VkShaderModule _module = VK_NULL_HANDLE;
		VkPipelineLayout _pipelineLayout = VK_NULL_HANDLE;
		VkPipeline _pipeline = VK_NULL_HANDLE;

	public:
		explicit TimestampConvertKernel(PrivateDevice& device);
		~TimestampConvertKernel();

		/**
		 * Records the pass over `count` 64-bit values at `source`, writing as many at `destination` (both
		 * 4-byte aligned): each value's low `validBits` bits, times `period` nanoseconds. The caller orders the
		 * pass against the work before and after it.
		 */
		void record(VkCommandBuffer commandBuffer, uint64_t source, uint64_t destination, uint32_t count, double period, uint32_t validBits);
	};
};
