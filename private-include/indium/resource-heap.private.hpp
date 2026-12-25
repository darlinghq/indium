// Copyright (C) 2026 Lubos Dolezel
//
// Distributed under the terms in the LICENSE file at the root of this repository.

#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Indium {
	class PrivateDevice;
	class PrivateTexture;
	class PrivateSamplerState;

	/**
	 * The resource heap of a device (see Iridium::resourceHeapSet): one descriptor set that holds every texture and
	 * sampler whose resource ID an app asked for, at the element the ID names. A function that reads textures or
	 * samplers from an argument buffer indexes it with the ID it reads, so the same textures are reachable from every
	 * pipeline without any binding of their own.
	 *
	 * The set is updated after it is bound (descriptor indexing's update-after-bind), so that a texture can be added
	 * while command buffers that use the heap are recorded or run. An element that is freed is only reused after many
	 * others, since work that the GPU has not finished may still name it.
	 */
	class ResourceHeap {
	public:
		explicit ResourceHeap(PrivateDevice& device);
		~ResourceHeap();

		ResourceHeap(const ResourceHeap&) = delete;
		ResourceHeap& operator=(const ResourceHeap&) = delete;

		/** Why the device cannot have the heap, or an empty string when it can. */
		const std::string& unavailableReason() const { return _unavailableReason; }

		/** The layout of the heap's set; VK_NULL_HANDLE when the device cannot have the heap. */
		VkDescriptorSetLayout layout();
		/** A layout of no bindings, for the sets a pipeline layout skips before the heap's. */
		VkDescriptorSetLayout emptyLayout();
		/** The heap's set; VK_NULL_HANDLE when the device cannot have the heap. */
		VkDescriptorSet set();

		/** Puts `texture` into the heap and returns its element, or 0 when it cannot be added. */
		uint32_t addTexture(PrivateTexture& texture);
		/** Puts `sampler` into the heap and returns its element, or 0 when it cannot be added. */
		uint32_t addSampler(PrivateSamplerState& sampler);
		/** The element `element` of the textures is free again (its texture is gone). */
		void removeTexture(uint32_t element);
		/** The element `element` of the samplers is free again (its sampler is gone). */
		void removeSampler(uint32_t element);

	private:
		struct Elements {
			uint32_t count = 0;
			// the next element never used yet; element 0 is no resource
			uint32_t next = 1;
			// freed elements, oldest first
			std::vector<uint32_t> freed;
			size_t freedStart = 0;

			uint32_t take();
			void give(uint32_t element);
		};

		bool create();

		PrivateDevice& _device;
		std::mutex _mutex;
		bool _created = false;
		std::string _unavailableReason;
		VkDescriptorSetLayout _layout = VK_NULL_HANDLE;
		VkDescriptorSetLayout _emptyLayout = VK_NULL_HANDLE;
		VkDescriptorPool _pool = VK_NULL_HANDLE;
		VkDescriptorSet _set = VK_NULL_HANDLE;
		Elements _textures;
		Elements _samplers;
	};
};
