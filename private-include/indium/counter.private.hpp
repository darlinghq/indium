// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/counter.hpp>
#include <indium/buffer.hpp>

#include <vulkan/vulkan.h>

#include <memory>

namespace Indium {
	class PrivateDevice;

	/**
	 * A counter sample buffer for the timestamp counter set, backed by a Vulkan timestamp query pool.
	 */
	class PrivateCounterSampleBuffer: public CounterSampleBuffer {
	private:
		std::shared_ptr<PrivateDevice> _device;
		VkQueryPool _pool = VK_NULL_HANDLE;
		size_t _sampleCount;
		// the ticks of each sample, copied from its query right after it is written, so that resolving into a
		// buffer never waits for a query that was never written; zero until then
		std::shared_ptr<Buffer> _ticks;

	public:
		PrivateCounterSampleBuffer(std::shared_ptr<PrivateDevice> device, VkQueryPool pool, size_t sampleCount, std::shared_ptr<Buffer> ticks);
		~PrivateCounterSampleBuffer();

		virtual std::shared_ptr<Device> device() override;
		virtual size_t sampleCount() override;
		virtual std::vector<char> resolveCounterRange(Range<size_t> range) override;

		/** The buffer of the samples' ticks, one 64-bit value each, on the device's timeline. */
		const std::shared_ptr<Buffer>& ticks() const { return _ticks; }

		/**
		 * Records a timestamp into sample `index` at `stage`, replacing any earlier value. It must be
		 * called outside a render pass, because the sample is reset first. An index at or past the
		 * sample count, or counterDontSample, records nothing.
		 */
		void record(VkCommandBuffer commandBuffer, size_t index, VkPipelineStageFlagBits stage);

		/**
		 * Records `buffer`'s sample at `index` if `buffer` is one of ours; anything else records nothing.
		 */
		static void record(const std::shared_ptr<CounterSampleBuffer>& buffer, VkCommandBuffer commandBuffer, size_t index, VkPipelineStageFlagBits stage);
	};
};
