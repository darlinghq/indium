// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace Indium {
	class PrivateDevice;
	class CommandTimestampPool;

	class CommandTimestamps {
	public:
		~CommandTimestamps();

		void recordStart(VkCommandBuffer commandBuffer);
		void recordEnd(VkCommandBuffer commandBuffer);
		void resolve();
		bool timeRange(uint64_t* startNanoseconds, uint64_t* endNanoseconds) const;

	private:
		friend class CommandTimestampPool;
		CommandTimestamps(CommandTimestampPool& owner, uint32_t firstQuery);

		CommandTimestampPool* _owner;
		uint32_t _firstQuery;
		mutable std::mutex _mutex;
		uint64_t _startNanoseconds = 0;
		uint64_t _endNanoseconds = 0;
		bool _resolved = false;
	};

	class CommandTimestampPool {
	public:
		explicit CommandTimestampPool(PrivateDevice& device);
		~CommandTimestampPool();

		std::shared_ptr<CommandTimestamps> acquire();
		VkQueryPool pool() const { return _pool; }
		PrivateDevice& device() const { return _device; }

	private:
		friend class CommandTimestamps;
		void release(uint32_t firstQuery);

		static constexpr uint32_t queryCount = 4096;
		PrivateDevice& _device;
		VkQueryPool _pool = VK_NULL_HANDLE;
		// Each command buffer copies its two results here. Reading the query pool itself can block behind the
		// command buffers submitted later (seen with lavapipe), which holds back their completion.
		VkBuffer _results = VK_NULL_HANDLE;
		VkDeviceMemory _resultsMemory = VK_NULL_HANDLE;
		uint64_t* _mapped = nullptr;
		std::mutex _mutex;
		std::vector<uint32_t> _freePairs;
	};
}
