// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <algorithm>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace Indium {
	/**
	 * The descriptor sets of one pipeline that the encoders are done with, to be written again for later
	 * draws and dispatches: on some drivers allocating a set costs many times what writing it does.
	 * A group is the sets of one draw or dispatch, in the order of the pipeline's set layouts.
	 * An encoder holds the recycler of the groups it took, and gives them back when it is destroyed,
	 * which is after its command buffer has completed.
	 */
	class DescriptorSetRecycler {
		INDIUM_PREVENT_COPY(DescriptorSetRecycler);

	public:
		// The sets a pipeline keeps; beyond that the encoder allocates its own, as it does without a recycler.
		static constexpr size_t maxSets = 4096;

		explicit DescriptorSetRecycler(std::shared_ptr<PrivateDevice> device): _device(std::move(device)) {}

		~DescriptorSetRecycler() {
			for (auto pool: _pools) {
				DynamicVK::vkDestroyDescriptorPool(_device->device(), pool, nullptr);
			}
		}

		/**
		 * Fills `sets` with a group of `count` sets, reused or new, or returns false when the pipeline has
		 * all it may keep. `needed` says how many descriptors of each type one group takes, and is only asked
		 * when a pool has to be made.
		 */
		template<typename Needed>
		bool take(const VkDescriptorSetLayout* layouts, uint32_t count, VkDescriptorSet* sets, Needed&& needed) {
			std::lock_guard<std::mutex> lock(_mutex);

			if (_free.size() >= count) {
				std::copy(_free.end() - count, _free.end(), sets);
				_free.resize(_free.size() - count);
				return true;
			}

			if (_allocated + count > maxSets) {
				return false;
			}
			if (_groupsLeft == 0) {
				std::vector<VkDescriptorPoolSize> sizes = needed();
				for (auto& size: sizes) {
					size.descriptorCount *= groupsPerPool;
				}
				if (sizes.empty()) {
					sizes.push_back({ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 });
				}
				VkDescriptorPoolCreateInfo createInfo {};
				createInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
				createInfo.maxSets = groupsPerPool * count;
				createInfo.poolSizeCount = sizes.size();
				createInfo.pPoolSizes = sizes.data();
				VkDescriptorPool pool = VK_NULL_HANDLE;
				if (DynamicVK::vkCreateDescriptorPool(_device->device(), &createInfo, nullptr, &pool) != VK_SUCCESS) {
					throw std::runtime_error("Failed to create a descriptor pool");
				}
				_pools.push_back(pool);
				_groupsLeft = groupsPerPool;
			}

			VkDescriptorSetAllocateInfo allocateInfo {};
			allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			allocateInfo.descriptorPool = _pools.back();
			allocateInfo.descriptorSetCount = count;
			allocateInfo.pSetLayouts = layouts;
			if (DynamicVK::vkAllocateDescriptorSets(_device->device(), &allocateInfo, sets) != VK_SUCCESS) {
				throw std::runtime_error("Failed to allocate descriptor sets");
			}
			--_groupsLeft;
			_allocated += count;
			return true;
		}

		/** Takes back whole groups that the GPU is done with. */
		void give(const std::vector<VkDescriptorSet>& sets) {
			std::lock_guard<std::mutex> lock(_mutex);
			_free.insert(_free.end(), sets.begin(), sets.end());
		}

	private:
		static constexpr uint32_t groupsPerPool = 16;

		std::shared_ptr<PrivateDevice> _device;
		std::mutex _mutex;
		std::vector<VkDescriptorPool> _pools;
		std::vector<VkDescriptorSet> _free;
		size_t _allocated = 0;
		uint32_t _groupsLeft = 0;
	};
}
