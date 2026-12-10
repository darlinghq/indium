// Copyright (C) 2026 Darling developers
//
// Regression test for VkSurfaceKHR and SwapchainState destruction order in IndiumKit::Layer:
// - VUID-vkDestroySurfaceKHR-surface-01266: vkDestroySurfaceKHR must not run while any
//   VkSwapchainKHR created on that surface is still alive.
// - onSurfaceDestroyed runs strictly after vkDestroySurfaceKHR, and never if Layer::make returns null.

#include "fake-vulkan.hpp"

#include <indium-kit/layer.hpp>
#include <indium/device.private.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

#include <unistd.h>

namespace {

std::shared_ptr<IndiumKit::Layer> makeTrackedLayer(VkSurfaceKHR surface, const std::shared_ptr<Indium::Device>& device, size_t w = 64, size_t h = 64) {
	return IndiumKit::Layer::make(surface, device, w, h, []() {
		auto& st = fakeVulkanState();
		std::scoped_lock lock(st.mutex);
		st.record("on_surface_destroyed");
		st.cv.notify_all();
	});
}

int testWaiterDropsLastLayerRef(const std::shared_ptr<Indium::Device>& device) {
	fakeResetState();
	VkSurfaceKHR surface = fakeAllocSurface();
	auto& st = fakeVulkanState();
	{
		std::scoped_lock lock(st.mutex);
		st.blockWait = true;
		st.allowThroughId = 0;
	}

	auto layer = makeTrackedLayer(surface, device);
	auto drawable = layer ? layer->nextDrawable() : nullptr;
	if (!layer || !drawable) {
		std::printf("FAIL scenario 1: setup failed\n");
		return 1;
	}

	auto callbackDone = std::make_shared<std::atomic<bool>>(false);
	drawable->setPresentCallback([keepLayer = layer, callbackDone](bool) mutable {
		keepLayer.reset();
		callbackDone->store(true, std::memory_order_release);
		auto& s = fakeVulkanState();
		std::scoped_lock lock(s.mutex);
		s.cv.notify_all();
	});
	drawable->present();
	drawable.reset();
	layer.reset();

	{
		std::unique_lock lock(st.mutex);
		if (!st.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return st.waitEnteredCount >= 1; })) {
			std::printf("FAIL scenario 1: waiter never entered vkWaitForPresentKHR\n");
			return 1;
		}
		st.blockWait = false;
		st.cv.notify_all();
		if (!st.cv.wait_for(lock, std::chrono::seconds(5), [&]() {
			return callbackDone->load(std::memory_order_acquire) && findVulkanEvent(st.events, "on_surface_destroyed") >= 0;
		})) {
			std::printf("FAIL scenario 1: timed out waiting for cleanup\n");
			return 1;
		}
	}

	std::scoped_lock lock(st.mutex);
	if (st.surfaceDestroyedWhileSwapchainAlive || st.waitCalledOnDestroyedObject || st.swapchainCreatedOnDestroyedSurface) {
		std::printf("FAIL scenario 1: lifetime violation\n");
		return 1;
	}
	int iWait = findVulkanEvent(st.events, "wait_present_1");
	int iSwap = findVulkanEvent(st.events, "destroy_swapchain");
	int iSurf = findVulkanEvent(st.events, "destroy_surface");
	int iCb = findVulkanEvent(st.events, "on_surface_destroyed");
	if (!(iWait >= 0 && iSwap > iWait && iSurf > iSwap && iCb > iSurf)) {
		std::printf("FAIL scenario 1: bad event order (%d, %d, %d, %d)\n", iWait, iSwap, iSurf, iCb);
		return 1;
	}
	return 0;
}

int testTwoQueuedPresentsFirstDropsLastLayerRef(const std::shared_ptr<Indium::Device>& device) {
	fakeResetState();
	VkSurfaceKHR surface = fakeAllocSurface();
	auto& st = fakeVulkanState();
	{
		std::scoped_lock lock(st.mutex);
		st.blockWait = true;
		st.allowThroughId = 0;
	}

	auto layer = makeTrackedLayer(surface, device);
	auto d1 = layer ? layer->nextDrawable() : nullptr;
	auto d2 = layer ? layer->nextDrawable() : nullptr;
	if (!layer || !d1 || !d2) {
		std::printf("FAIL scenario 2: setup failed\n");
		return 1;
	}

	auto secondDone = std::make_shared<std::atomic<bool>>(false);
	d1->setPresentCallback([keepLayer = layer](bool) mutable { keepLayer.reset(); });
	d2->setPresentCallback([secondDone](bool) {
		secondDone->store(true, std::memory_order_release);
		auto& s = fakeVulkanState();
		std::scoped_lock lock(s.mutex);
		s.cv.notify_all();
	});
	d1->present();
	d2->present();
	d1.reset();
	d2.reset();
	layer.reset();

	{
		std::unique_lock lock(st.mutex);
		if (!st.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return st.waitEnteredCount >= 1; })) {
			std::printf("FAIL scenario 2: wait #1 did not enter\n");
			return 1;
		}
		st.allowThroughId = 1;
		st.cv.notify_all();

		if (!st.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return st.waitEnteredCount >= 2; })) {
			std::printf("FAIL scenario 2: wait #2 did not enter\n");
			return 1;
		}
		if (st.liveSwapchains.empty() || st.liveSurfaces.empty() || findVulkanEvent(st.events, "on_surface_destroyed") >= 0) {
			std::printf("FAIL scenario 2: premature destruction while present #2 still pending\n");
			return 1;
		}
		st.blockWait = false;
		st.cv.notify_all();
		if (!st.cv.wait_for(lock, std::chrono::seconds(5), [&]() {
			return secondDone->load(std::memory_order_acquire) && findVulkanEvent(st.events, "on_surface_destroyed") >= 0;
		})) {
			std::printf("FAIL scenario 2: timed out waiting for cleanup\n");
			return 1;
		}
	}

	std::scoped_lock lock(st.mutex);
	if (st.surfaceDestroyedWhileSwapchainAlive || st.waitCalledOnDestroyedObject) {
		std::printf("FAIL scenario 2: lifetime violation\n");
		return 1;
	}
	int iWait2 = findVulkanEvent(st.events, "wait_present_2");
	int iSwap = findVulkanEvent(st.events, "destroy_swapchain");
	int iSurf = findVulkanEvent(st.events, "destroy_surface");
	int iCb = findVulkanEvent(st.events, "on_surface_destroyed");
	if (!(iWait2 >= 0 && iSwap > iWait2 && iSurf > iSwap && iCb > iSurf)) {
		std::printf("FAIL scenario 2: bad event order\n");
		return 1;
	}
	return 0;
}

int testResizeKeepsSurfaceAcrossOldSwapchainTeardown(const std::shared_ptr<Indium::Device>& device) {
	fakeResetState();
	VkSurfaceKHR surface = fakeAllocSurface();
	auto& st = fakeVulkanState();
	auto layer = makeTrackedLayer(surface, device, 64, 64);
	auto oldDrawable = layer ? layer->nextDrawable() : nullptr;
	if (!layer || !oldDrawable) {
		std::printf("FAIL scenario 3: setup failed\n");
		return 1;
	}
	layer->setFramebufferSize(128, 128);
	auto newDrawable = layer->nextDrawable();
	if (!newDrawable) {
		std::printf("FAIL scenario 3: resize nextDrawable failed\n");
		return 1;
	}
	{
		std::scoped_lock lock(st.mutex);
		if (st.liveSwapchains.size() != 2 || st.liveSurfaces.size() != 1) {
			std::printf("FAIL scenario 3: expected both old and new swapchain alive\n");
			return 1;
		}
	}
	newDrawable.reset();
	layer.reset();
	{
		std::scoped_lock lock(st.mutex);
		if (st.liveSurfaces.empty() || findVulkanEvent(st.events, "on_surface_destroyed") >= 0) {
			std::printf("FAIL scenario 3: surface destroyed while oldDrawable held old swapchain\n");
			return 1;
		}
	}
	oldDrawable.reset();
	std::scoped_lock lock(st.mutex);
	int iSurf = findVulkanEvent(st.events, "destroy_surface");
	int iCb = findVulkanEvent(st.events, "on_surface_destroyed");
	if (!st.liveSwapchains.empty() || !st.liveSurfaces.empty() || st.surfaceDestroyedWhileSwapchainAlive || iSurf < 0 || iCb <= iSurf) {
		std::printf("FAIL scenario 3: bad resize teardown state\n");
		return 1;
	}
	return 0;
}

int testPendingAcquireTimeoutTeardown(const std::shared_ptr<Indium::Device>& device) {
	fakeResetState();
	VkSurfaceKHR surface = fakeAllocSurface();
	auto& st = fakeVulkanState();
	auto layer = makeTrackedLayer(surface, device);
	if (!layer) {
		std::printf("FAIL scenario 4: setup failed\n");
		return 1;
	}
	{
		std::scoped_lock lock(st.mutex);
		st.timeoutAcquireFence = true;
	}
	if (layer->nextDrawable(0) != nullptr) {
		std::printf("FAIL scenario 4: expected nextDrawable(0) timeout\n");
		return 1;
	}
	layer.reset();
	std::scoped_lock lock(st.mutex);
	if (!st.liveSwapchains.empty() || !st.liveSurfaces.empty() || st.surfaceDestroyedWhileSwapchainAlive ||
	    findVulkanEvent(st.events, "on_surface_destroyed") < 0) {
		std::printf("FAIL scenario 4: bad acquire-pending teardown\n");
		return 1;
	}
	return 0;
}

int testMakeFailurePathsLeaveSurfaceAndSkipCallback(const std::shared_ptr<Indium::Device>& device) {
	for (bool canPresentFail : { false, true }) {
		fakeResetState();
		VkSurfaceKHR surface = fakeAllocSurface();
		auto& st = fakeVulkanState();
		{
			std::scoped_lock lock(st.mutex);
			st.failCreateSwapchain = !canPresentFail;
			st.failCanPresent = canPresentFail;
		}
		bool callbackCalled = false;
		auto layer = IndiumKit::Layer::make(surface, device, 64, 64, [&callbackCalled]() {
			callbackCalled = true;
		});
		if (layer != nullptr) {
			std::printf("FAIL scenario 5 (%d): expected null\n", canPresentFail);
			return 1;
		}
		std::scoped_lock lock(st.mutex);
		if (!st.liveSurfaces.count(surface) || callbackCalled) {
			std::printf("FAIL scenario 5 (%d): surface destroyed or callback ran on failure\n", canPresentFail);
			return 1;
		}
	}
	return 0;
}

int testFourArgCompatibility(const std::shared_ptr<Indium::Device>& device) {
	fakeResetState();
	VkSurfaceKHR surface = fakeAllocSurface();
	auto layer = IndiumKit::Layer::make(surface, device, 64, 64);
	if (!layer) {
		std::printf("FAIL scenario 6: 4-arg Layer::make returned null\n");
		return 1;
	}
	layer.reset();
	auto& st = fakeVulkanState();
	std::scoped_lock lock(st.mutex);
	int iSwap = findVulkanEvent(st.events, "destroy_swapchain");
	int iSurf = findVulkanEvent(st.events, "destroy_surface");
	if (!(iSwap >= 0 && iSurf > iSwap) || st.surfaceDestroyedWhileSwapchainAlive) {
		std::printf("FAIL scenario 6: bad destroy order\n");
		return 1;
	}
	return 0;
}

} // namespace

int main() {
	std::thread([]() {
		std::this_thread::sleep_for(std::chrono::seconds(30));
		std::printf("FAIL timed out\n");
		std::fflush(stdout);
		_exit(1);
	}).detach();

	Indium::globalInstance = fakeDispatchable<VkInstance>(0x1234);
	Indium::DynamicVK::vkGetInstanceProcAddr = &fake_vk::getInstanceProcAddr;

	int failures = 0;
	std::weak_ptr<Indium::Device> weakDevice;
	{
		auto device = std::make_shared<Indium::PrivateDevice>(fakeDispatchable<VkPhysicalDevice>(0x5678));
		weakDevice = device;
		failures += testWaiterDropsLastLayerRef(device);
		failures += testTwoQueuedPresentsFirstDropsLastLayerRef(device);
		failures += testResizeKeepsSurfaceAcrossOldSwapchainTeardown(device);
		failures += testPendingAcquireTimeoutTeardown(device);
		failures += testMakeFailurePathsLeaveSurfaceAndSkipCallback(device);
		failures += testFourArgCompatibility(device);
	}

	// Detached waiter threads hold a shared_ptr<PrivateDevice>; wait until ~PrivateDevice finishes
	// (vkDestroyDevice runs) before clearing global Vulkan dispatch state.
	{
		auto& st = fakeVulkanState();
		std::unique_lock lock(st.mutex);
		if (!st.cv.wait_for(lock, std::chrono::seconds(5), [&]() { return st.deviceDestroyed.load(std::memory_order_acquire) && weakDevice.expired(); })) {
			std::printf("FAIL detached waiter still holds device at exit\n");
			++failures;
		}
	}

	Indium::globalInstance = VK_NULL_HANDLE;
	Indium::DynamicVK::vkGetInstanceProcAddr = nullptr;

	if (failures > 0) {
		return 1;
	}
	std::printf("PASS all surface lifetime scenarios\n");
	return 0;
}
