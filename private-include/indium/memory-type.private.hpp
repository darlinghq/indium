#pragma once

#include <indium/types.hpp>

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>

namespace Indium {
	// Shared and Managed resources need memory the CPU can map (coherent for Shared, whose writes Metal
	// does not ask to be flushed), and take the first such type: moving them into DEVICE_LOCAL and
	// HOST_VISIBLE (BAR) memory would make their CPU reads uncached. Private and Memoryless resources are
	// only touched by the GPU, so they take the first DEVICE_LOCAL type. The Vulkan specification orders
	// memory types so that a type whose properties are a subset of another's comes first, so the first
	// allowed type can be one without DEVICE_LOCAL (system memory the GPU reads over the bus) even where
	// device memory is available; that one is only the fallback.
	//
	// The same ordering rule puts a write-combined type before the cached one, so on a device whose host-visible
	// memory is also device-local (one memory shared by CPU and GPU) the first fit can be uncached while a
	// type with the same flags plus HOST_CACHED follows it. Both are the same physical memory there, and a CPU
	// read of the uncached one is slow (Metal's Shared storage is read back by the CPU: getBytes, contents()),
	// so the cached twin wins, unless the resource asked for write-combined CPU access. Where the first fit is not
	// device-local nothing changes.
	// The first type after `index` that is allowed, and has `index`'s flags plus HOST_CACHED, when `index` is
	// device-local, host-visible and uncached; otherwise `index`.
	inline size_t cachedTwin(const VkPhysicalDeviceMemoryProperties& memory, uint32_t memoryTypeBits, size_t index) {
		constexpr VkMemoryPropertyFlags deviceLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		constexpr VkMemoryPropertyFlags cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

		auto flags = memory.memoryTypes[index].propertyFlags;
		if ((flags & (deviceLocal | cached)) != deviceLocal) {
			return index;
		}
		for (size_t i = index + 1; i < memory.memoryTypeCount; ++i) {
			// a type with all of `flags` is as coherent as the one it replaces
			if ((memoryTypeBits & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & (flags | cached)) == (flags | cached)) {
				return i;
			}
		}
		return index;
	}

	inline size_t chooseMemoryType(const VkPhysicalDeviceMemoryProperties& memory, uint32_t memoryTypeBits, StorageMode storageMode, CPUCacheMode cacheMode) {
		bool hostAccess = storageMode == StorageMode::Shared || storageMode == StorageMode::Managed;
		size_t firstFit = SIZE_MAX;

		for (size_t i = 0; i < memory.memoryTypeCount; ++i) {
			auto flags = memory.memoryTypes[i].propertyFlags;

			if ((memoryTypeBits & (1u << i)) == 0) {
				continue;
			}
			if (hostAccess && (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0) {
				continue;
			}
			if (storageMode == StorageMode::Shared && (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0) {
				continue;
			}

			if (hostAccess) {
				return cacheMode == CPUCacheMode::WriteCombined ? i : cachedTwin(memory, memoryTypeBits, i);
			}
			if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
				return i;
			}
			if (firstFit == SIZE_MAX) {
				firstFit = i;
			}
		}

		return firstFit;
	}
};
