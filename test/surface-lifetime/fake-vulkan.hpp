#pragma once

#include <indium/dynamic-vk.hpp>
#include <indium/instance.private.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

struct FakeVulkanState {
	using Clock = std::chrono::steady_clock;
	std::mutex mutex;
	std::condition_variable cv;

	uint64_t nextHandle = 1;
	std::set<VkSurfaceKHR> liveSurfaces;
	std::set<VkSwapchainKHR> liveSwapchains;
	std::map<VkSwapchainKHR, VkSurfaceKHR> swapchainSurface;
	std::vector<std::string> events;

	bool failCreateSwapchain = false;
	bool failCanPresent = false;
	bool timeoutAcquireFence = false;
	bool timeoutPresentWait = false;
	Clock::time_point presentReadyAt = Clock::time_point::min();
	Clock::time_point acquireReadyAt = Clock::time_point::min();
	Clock::time_point acquireFenceReadyAt = Clock::time_point::min();
	bool blockWait = false;
	int waitEnteredCount = 0;
	uint64_t longestPresentWait = 0;
	uint64_t longestAcquireWait = 0;
	uint64_t allowThroughId = 0;

	bool surfaceDestroyedWhileSwapchainAlive = false;
	bool waitCalledOnDestroyedObject = false;
	bool swapchainCreatedOnDestroyedSurface = false;
	std::atomic<bool> deviceDestroyed { false };

	void record(const std::string& e) {
		events.push_back(e);
	}
};

inline FakeVulkanState& fakeVulkanState() {
	static auto* s = new FakeVulkanState;
	return *s;
}

template <typename T>
inline T fakeNonDispatchable(uint64_t id) {
#if VK_USE_64_BIT_PTR_DEFINES == 1
	return reinterpret_cast<T>(static_cast<uintptr_t>(id));
#else
	return static_cast<T>(id);
#endif
}

template <typename T>
inline T fakeDispatchable(uint64_t id) {
	return reinterpret_cast<T>(static_cast<uintptr_t>(id));
}

inline VkSurfaceKHR fakeAllocSurface() {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	auto surface = fakeNonDispatchable<VkSurfaceKHR>(0x5000 + (++st.nextHandle));
	st.liveSurfaces.insert(surface);
	return surface;
}

inline void fakeResetState() {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	st.liveSurfaces.clear();
	st.liveSwapchains.clear();
	st.swapchainSurface.clear();
	st.events.clear();
	st.failCreateSwapchain = false;
	st.failCanPresent = false;
	st.timeoutAcquireFence = false;
	st.timeoutPresentWait = false;
	st.presentReadyAt = FakeVulkanState::Clock::time_point::min();
	st.acquireReadyAt = FakeVulkanState::Clock::time_point::min();
	st.acquireFenceReadyAt = FakeVulkanState::Clock::time_point::min();
	st.blockWait = false;
	st.waitEnteredCount = 0;
	st.longestPresentWait = 0;
	st.longestAcquireWait = 0;
	st.allowThroughId = 0;
	st.surfaceDestroyedWhileSwapchainAlive = false;
	st.waitCalledOnDestroyedObject = false;
	st.swapchainCreatedOnDestroyedSurface = false;
}

inline int findVulkanEvent(const std::vector<std::string>& events, const std::string& target) {
	for (size_t i = 0; i < events.size(); ++i) {
		if (events[i] == target) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

namespace fake_vk {

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* props) {
	std::memset(props, 0, sizeof(*props));
	props->apiVersion = VK_API_VERSION_1_3;
	props->vendorID = 0x1000;
	props->deviceID = 0x0001;
	std::snprintf(props->deviceName, sizeof(props->deviceName), "FakePresentDevice");
	props->limits.maxImageDimension2D = 4096;
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceProperties2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2* props2) {
	getPhysicalDeviceProperties(pd, &props2->properties);
	for (auto* ext = static_cast<VkBaseOutStructure*>(props2->pNext); ext; ext = ext->pNext) {
		if (ext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES) {
			std::memset(reinterpret_cast<VkPhysicalDeviceIDProperties*>(ext)->deviceUUID, 0x42, VK_UUID_SIZE);
		}
	}
}

VKAPI_ATTR inline void VKAPI_CALL getQueueFamilyProperties(VkPhysicalDevice, uint32_t* count, VkQueueFamilyProperties* props) {
	if (!props) {
		*count = 1;
		return;
	}
	if (*count > 0) {
		std::memset(props, 0, sizeof(*props));
		props[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
		props[0].queueCount = 1;
		props[0].timestampValidBits = 64;
		*count = 1;
	}
}

VKAPI_ATTR inline void VKAPI_CALL getMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* props) {
	std::memset(props, 0, sizeof(*props));
	props->memoryTypeCount = 1;
	props->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	props->memoryHeapCount = 1;
	props->memoryHeaps[0].size = 256ULL * 1024 * 1024;
	props->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}

VKAPI_ATTR inline VkResult VKAPI_CALL enumerateDeviceExtensions(VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* props) {
	static const char* const exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_PRESENT_ID_EXTENSION_NAME, VK_KHR_PRESENT_WAIT_EXTENSION_NAME };
	if (!props) {
		*count = 3;
		return VK_SUCCESS;
	}
	uint32_t n = std::min<uint32_t>(*count, 3);
	for (uint32_t i = 0; i < n; ++i) {
		std::memset(&props[i], 0, sizeof(props[i]));
		std::snprintf(props[i].extensionName, sizeof(props[i].extensionName), "%s", exts[i]);
		props[i].specVersion = 1;
	}
	*count = n;
	return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL getFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* features2) {
	std::memset(&features2->features, 0, sizeof(features2->features));
	for (auto* ext = static_cast<VkBaseOutStructure*>(features2->pNext); ext; ext = ext->pNext) {
		if (ext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR) {
			reinterpret_cast<VkPhysicalDevicePresentIdFeaturesKHR*>(ext)->presentId = VK_TRUE;
		} else if (ext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR) {
			reinterpret_cast<VkPhysicalDevicePresentWaitFeaturesKHR*>(ext)->presentWait = VK_TRUE;
		}
	}
}

VKAPI_ATTR inline void VKAPI_CALL getFormatProperties(VkPhysicalDevice, VkFormat, VkFormatProperties* props) {
	std::memset(props, 0, sizeof(*props));
}

VKAPI_ATTR inline VkResult VKAPI_CALL createDevice(VkPhysicalDevice, const VkDeviceCreateInfo*, const VkAllocationCallbacks*, VkDevice* device) {
	*device = fakeDispatchable<VkDevice>(0xD100);
	return VK_SUCCESS;
}
VKAPI_ATTR inline void VKAPI_CALL noopDestroyDevice(VkDevice, const VkAllocationCallbacks*) {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	st.deviceDestroyed.store(true, std::memory_order_release);
	st.cv.notify_all();
}
VKAPI_ATTR inline void VKAPI_CALL getDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* queue) {
	*queue = fakeDispatchable<VkQueue>(0xE100);
}
template <typename H>
inline H allocFakeHandle() {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	return fakeNonDispatchable<H>(++st.nextHandle);
}
VKAPI_ATTR inline VkResult VKAPI_CALL createSemaphore(VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* s) { *s = allocFakeHandle<VkSemaphore>(); return VK_SUCCESS; }
VKAPI_ATTR inline void VKAPI_CALL noopDestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
VKAPI_ATTR inline VkResult VKAPI_CALL createCommandPool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* p) { *p = allocFakeHandle<VkCommandPool>(); return VK_SUCCESS; }
VKAPI_ATTR inline void VKAPI_CALL noopDestroyCommandPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) {}
VKAPI_ATTR inline VkResult VKAPI_CALL createPipelineCache(VkDevice, const VkPipelineCacheCreateInfo*, const VkAllocationCallbacks*, VkPipelineCache* c) { *c = allocFakeHandle<VkPipelineCache>(); return VK_SUCCESS; }
VKAPI_ATTR inline void VKAPI_CALL noopDestroyPipelineCache(VkDevice, VkPipelineCache, const VkAllocationCallbacks*) {}
VKAPI_ATTR inline VkResult VKAPI_CALL getPipelineCacheData(VkDevice, VkPipelineCache, size_t* n, void*) { *n = 0; return VK_SUCCESS; }
VKAPI_ATTR inline VkResult VKAPI_CALL mergePipelineCaches(VkDevice, VkPipelineCache, uint32_t, const VkPipelineCache*) { return VK_SUCCESS; }
VKAPI_ATTR inline VkResult VKAPI_CALL queueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) { return VK_SUCCESS; }

VKAPI_ATTR inline VkResult VKAPI_CALL getSurfaceSupport(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32* supported) {
	std::scoped_lock lock(fakeVulkanState().mutex);
	*supported = fakeVulkanState().failCanPresent ? VK_FALSE : VK_TRUE;
	return VK_SUCCESS;
}

VKAPI_ATTR inline VkResult VKAPI_CALL getSurfaceCapabilities(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR* caps) {
	std::memset(caps, 0, sizeof(*caps));
	caps->minImageCount = 2;
	caps->maxImageCount = 4;
	caps->currentExtent = { UINT32_MAX, UINT32_MAX };
	caps->minImageExtent = { 1, 1 };
	caps->maxImageExtent = { 4096, 4096 };
	caps->maxImageArrayLayers = 1;
	caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	caps->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	return VK_SUCCESS;
}

VKAPI_ATTR inline VkResult VKAPI_CALL getSurfaceFormats(VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats) {
	if (!formats) { *count = 1; return VK_SUCCESS; }
	if (*count > 0) { formats[0] = { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR }; *count = 1; }
	return VK_SUCCESS;
}

VKAPI_ATTR inline VkResult VKAPI_CALL getSurfacePresentModes(VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkPresentModeKHR* modes) {
	if (!modes) { *count = 1; return VK_SUCCESS; }
	if (*count > 0) { modes[0] = VK_PRESENT_MODE_FIFO_KHR; *count = 1; }
	return VK_SUCCESS;
}

VKAPI_ATTR inline VkResult VKAPI_CALL createSwapchain(VkDevice, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks*, VkSwapchainKHR* swapchain) {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	if (st.failCreateSwapchain) { return VK_ERROR_OUT_OF_HOST_MEMORY; }
	if (!st.liveSurfaces.count(info->surface)) { st.swapchainCreatedOnDestroyedSurface = true; }
	*swapchain = fakeNonDispatchable<VkSwapchainKHR>(++st.nextHandle);
	st.liveSwapchains.insert(*swapchain);
	st.swapchainSurface[*swapchain] = info->surface;
	st.record("create_swapchain");
	return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroySwapchain(VkDevice, VkSwapchainKHR swapchain, const VkAllocationCallbacks*) {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	st.liveSwapchains.erase(swapchain);
	st.swapchainSurface.erase(swapchain);
	st.record("destroy_swapchain");
	st.cv.notify_all();
}

VKAPI_ATTR inline VkResult VKAPI_CALL getSwapchainImages(VkDevice, VkSwapchainKHR, uint32_t* count, VkImage* images) {
	if (!images) { *count = 2; return VK_SUCCESS; }
	uint32_t n = std::min<uint32_t>(*count, 2);
	for (uint32_t i = 0; i < n; ++i) { images[i] = fakeNonDispatchable<VkImage>(0xA000 + i); }
	*count = n;
	return VK_SUCCESS;
}

VKAPI_ATTR inline VkResult VKAPI_CALL createImageView(VkDevice, const VkImageViewCreateInfo*, const VkAllocationCallbacks*, VkImageView* v) { *v = allocFakeHandle<VkImageView>(); return VK_SUCCESS; }
VKAPI_ATTR inline void VKAPI_CALL noopDestroyImageView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
VKAPI_ATTR inline VkResult VKAPI_CALL createFence(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence* f) { *f = allocFakeHandle<VkFence>(); return VK_SUCCESS; }
VKAPI_ATTR inline VkResult VKAPI_CALL waitForFences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t timeout) {
	auto& st = fakeVulkanState();
	std::unique_lock lock(st.mutex);
	st.longestAcquireWait = std::max(st.longestAcquireWait, timeout);
	if (st.timeoutAcquireFence && timeout == 0) {
		return VK_TIMEOUT;
	}
	const auto deadline = FakeVulkanState::Clock::now() + std::chrono::nanoseconds(timeout);
	while (FakeVulkanState::Clock::now() < st.acquireFenceReadyAt) {
		if (FakeVulkanState::Clock::now() >= deadline) {
			return VK_TIMEOUT;
		}
		st.cv.wait_until(lock, std::min(deadline, st.acquireFenceReadyAt));
	}
	return VK_SUCCESS;
}
VKAPI_ATTR inline VkResult VKAPI_CALL resetFences(VkDevice, uint32_t, const VkFence*) { return VK_SUCCESS; }
VKAPI_ATTR inline void VKAPI_CALL noopDestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {}
VKAPI_ATTR inline VkResult VKAPI_CALL acquireNextImage(VkDevice, VkSwapchainKHR, uint64_t timeout, VkSemaphore, VkFence, uint32_t* idx) {
	auto& st = fakeVulkanState();
	std::unique_lock lock(st.mutex);
	st.longestAcquireWait = std::max(st.longestAcquireWait, timeout);
	const auto deadline = FakeVulkanState::Clock::now() + std::chrono::nanoseconds(timeout);
	while (FakeVulkanState::Clock::now() < st.acquireReadyAt) {
		if (FakeVulkanState::Clock::now() >= deadline) {
			return timeout == 0 ? VK_NOT_READY : VK_TIMEOUT;
		}
		st.cv.wait_until(lock, std::min(deadline, st.acquireReadyAt));
	}
	static std::atomic<uint32_t> next { 0 };
	*idx = next.fetch_add(1) % 2;
	return VK_SUCCESS;
}
VKAPI_ATTR inline VkResult VKAPI_CALL queuePresent(VkQueue, const VkPresentInfoKHR*) { return VK_SUCCESS; }

VKAPI_ATTR inline VkResult VKAPI_CALL waitForPresent(VkDevice, VkSwapchainKHR swapchain, uint64_t presentId, uint64_t timeout) {
	auto& st = fakeVulkanState();
	std::unique_lock lock(st.mutex);
	++st.waitEnteredCount;
	st.longestPresentWait = std::max(st.longestPresentWait, timeout);
	st.cv.notify_all();
	if (st.blockWait) {
		st.cv.wait(lock, [&]() { return !st.blockWait || presentId <= st.allowThroughId; });
	}
	const auto deadline = FakeVulkanState::Clock::now() + std::chrono::nanoseconds(timeout);
	const auto readyAt = st.timeoutPresentWait ? FakeVulkanState::Clock::time_point::max() : st.presentReadyAt;
	st.cv.wait_until(lock, std::min(deadline, readyAt), [&]() { return FakeVulkanState::Clock::now() >= readyAt; });
	auto it = st.swapchainSurface.find(swapchain);
	if (!st.liveSwapchains.count(swapchain) || it == st.swapchainSurface.end() || !st.liveSurfaces.count(it->second)) {
		st.waitCalledOnDestroyedObject = true;
	}
	st.record("wait_present_" + std::to_string(presentId));
	return FakeVulkanState::Clock::now() >= readyAt ? VK_SUCCESS : VK_TIMEOUT;
}

VKAPI_ATTR inline VkResult VKAPI_CALL deviceWaitIdle(VkDevice) { return VK_SUCCESS; }

VKAPI_ATTR inline void VKAPI_CALL destroySurface(VkInstance, VkSurfaceKHR surface, const VkAllocationCallbacks*) {
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	for (const auto& [sw, s]: st.swapchainSurface) {
		if (s == surface && st.liveSwapchains.count(sw)) {
			st.surfaceDestroyedWhileSwapchainAlive = true;
		}
	}
	st.liveSurfaces.erase(surface);
	st.record("destroy_surface");
	st.cv.notify_all();
}

VKAPI_ATTR inline PFN_vkVoidFunction VKAPI_CALL getInstanceProcAddr(VkInstance, const char* name) {
	struct Entry { const char* name; PFN_vkVoidFunction fn; };
	static const Entry table[] = {
		{ "vkGetPhysicalDeviceProperties", reinterpret_cast<PFN_vkVoidFunction>(&getPhysicalDeviceProperties) },
		{ "vkGetPhysicalDeviceProperties2", reinterpret_cast<PFN_vkVoidFunction>(&getPhysicalDeviceProperties2) },
		{ "vkGetPhysicalDeviceQueueFamilyProperties", reinterpret_cast<PFN_vkVoidFunction>(&getQueueFamilyProperties) },
		{ "vkGetPhysicalDeviceMemoryProperties", reinterpret_cast<PFN_vkVoidFunction>(&getMemoryProperties) },
		{ "vkEnumerateDeviceExtensionProperties", reinterpret_cast<PFN_vkVoidFunction>(&enumerateDeviceExtensions) },
		{ "vkGetPhysicalDeviceFeatures2", reinterpret_cast<PFN_vkVoidFunction>(&getFeatures2) },
		{ "vkGetPhysicalDeviceFormatProperties", reinterpret_cast<PFN_vkVoidFunction>(&getFormatProperties) },
		{ "vkCreateDevice", reinterpret_cast<PFN_vkVoidFunction>(&createDevice) },
		{ "vkDestroyDevice", reinterpret_cast<PFN_vkVoidFunction>(&noopDestroyDevice) },
		{ "vkGetDeviceQueue", reinterpret_cast<PFN_vkVoidFunction>(&getDeviceQueue) },
		{ "vkCreateSemaphore", reinterpret_cast<PFN_vkVoidFunction>(&createSemaphore) },
		{ "vkDestroySemaphore", reinterpret_cast<PFN_vkVoidFunction>(&noopDestroySemaphore) },
		{ "vkCreateCommandPool", reinterpret_cast<PFN_vkVoidFunction>(&createCommandPool) },
		{ "vkDestroyCommandPool", reinterpret_cast<PFN_vkVoidFunction>(&noopDestroyCommandPool) },
		{ "vkCreatePipelineCache", reinterpret_cast<PFN_vkVoidFunction>(&createPipelineCache) },
		{ "vkDestroyPipelineCache", reinterpret_cast<PFN_vkVoidFunction>(&noopDestroyPipelineCache) },
		{ "vkGetPipelineCacheData", reinterpret_cast<PFN_vkVoidFunction>(&getPipelineCacheData) },
		{ "vkMergePipelineCaches", reinterpret_cast<PFN_vkVoidFunction>(&mergePipelineCaches) },
		{ "vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(&queueSubmit) },
		{ "vkGetPhysicalDeviceSurfaceSupportKHR", reinterpret_cast<PFN_vkVoidFunction>(&getSurfaceSupport) },
		{ "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", reinterpret_cast<PFN_vkVoidFunction>(&getSurfaceCapabilities) },
		{ "vkGetPhysicalDeviceSurfaceFormatsKHR", reinterpret_cast<PFN_vkVoidFunction>(&getSurfaceFormats) },
		{ "vkGetPhysicalDeviceSurfacePresentModesKHR", reinterpret_cast<PFN_vkVoidFunction>(&getSurfacePresentModes) },
		{ "vkCreateSwapchainKHR", reinterpret_cast<PFN_vkVoidFunction>(&createSwapchain) },
		{ "vkDestroySwapchainKHR", reinterpret_cast<PFN_vkVoidFunction>(&destroySwapchain) },
		{ "vkGetSwapchainImagesKHR", reinterpret_cast<PFN_vkVoidFunction>(&getSwapchainImages) },
		{ "vkCreateImageView", reinterpret_cast<PFN_vkVoidFunction>(&createImageView) },
		{ "vkDestroyImageView", reinterpret_cast<PFN_vkVoidFunction>(&noopDestroyImageView) },
		{ "vkCreateFence", reinterpret_cast<PFN_vkVoidFunction>(&createFence) },
		{ "vkWaitForFences", reinterpret_cast<PFN_vkVoidFunction>(&waitForFences) },
		{ "vkResetFences", reinterpret_cast<PFN_vkVoidFunction>(&resetFences) },
		{ "vkDestroyFence", reinterpret_cast<PFN_vkVoidFunction>(&noopDestroyFence) },
		{ "vkAcquireNextImageKHR", reinterpret_cast<PFN_vkVoidFunction>(&acquireNextImage) },
		{ "vkQueuePresentKHR", reinterpret_cast<PFN_vkVoidFunction>(&queuePresent) },
		{ "vkWaitForPresentKHR", reinterpret_cast<PFN_vkVoidFunction>(&waitForPresent) },
		{ "vkDeviceWaitIdle", reinterpret_cast<PFN_vkVoidFunction>(&deviceWaitIdle) },
		{ "vkDestroySurfaceKHR", reinterpret_cast<PFN_vkVoidFunction>(&destroySurface) },
	};
	for (const auto& entry: table) {
		if (std::strcmp(name, entry.name) == 0) {
			return entry.fn;
		}
	}
	return nullptr;
}

} // namespace fake_vk
