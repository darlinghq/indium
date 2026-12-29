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
#include <optional>
#include <set>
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

int testRetiringSwapchainDiscardsPendingFeedback(const std::shared_ptr<Indium::Device>& device) {
	fakeResetState();
	auto layer = makeTrackedLayer(fakeAllocSurface(), device);
	auto first = layer ? layer->nextDrawable() : nullptr;
	auto second = layer ? layer->nextDrawable() : nullptr;
	if (!first || !second) {
		return 1;
	}

	auto& st = fakeVulkanState();
	{
		std::scoped_lock lock(st.mutex);
		st.blockWait = true;
	}

	struct Feedback {
		bool replaced = false;
		bool called = false;
		bool displayed = false;
	};
	auto feedback = std::make_shared<Feedback>();
	first->setPresentCallback([layer, feedback](bool) {
		layer->setFramebufferSize(128, 128);
		feedback->replaced = layer->nextDrawable() != nullptr;
	});
	second->setPresentCallback([feedback](bool displayed) {
		auto& st = fakeVulkanState();
		std::scoped_lock lock(st.mutex);
		feedback->displayed = displayed;
		feedback->called = true;
		st.cv.notify_all();
	});
	first->present();
	second->present();
	std::unique_lock lock(st.mutex);
	st.blockWait = false;
	st.cv.notify_all();
	if (!st.cv.wait_for(lock, std::chrono::seconds(3), [&]() { return feedback->called; }) ||
		!feedback->replaced || feedback->displayed || findVulkanEvent(st.events, "wait_present_2") >= 0) {
		std::puts("FAIL retired swapchain must drop pending feedback without a Vulkan wait");
		return 1;
	}
	return 0;
}

class PresentTestDevice final: public Indium::PrivateDevice {
public:
	using PrivateDevice::PrivateDevice;

	std::shared_ptr<Indium::Texture> substitute;
	unsigned allocated = 0;

	std::shared_ptr<Indium::Texture> newTexture(const Indium::TextureDescriptor& desc) override {
		if (desc.width != 64 || desc.height != 64 || desc.pixelFormat != Indium::PixelFormat::BGRA8Unorm) {
			return nullptr;
		}
		++allocated;
		// Model a new allocation with its own lifetime, without creating a Vulkan image.
		return { std::make_shared<std::shared_ptr<Indium::Texture>>(substitute), substitute.get() };
	}
};

int testTimedOutPresentReleasesDrawable(const std::shared_ptr<PresentTestDevice>& device) {
	using Clock = FakeVulkanState::Clock;
	using namespace std::chrono_literals;
	fakeResetState();
	device->allocated = 0;
	auto layer = makeTrackedLayer(fakeAllocSurface(), device);
	auto native = layer ? layer->nextDrawable() : nullptr;
	auto spareLayer = makeTrackedLayer(fakeAllocSurface(), device);
	auto spare = spareLayer ? spareLayer->nextDrawable() : nullptr;
	if (!native || !spare) {
		return 1;
	}
	device->substitute = spare->texture();

	auto& st = fakeVulkanState();
	{
		std::scoped_lock lock(st.mutex);
		st.timeoutPresentWait = true;
		st.acquireFenceReadyAt = Clock::time_point::max();
	}

	auto feedback = std::make_shared<std::vector<bool>>();
	native->setPresentCallback([feedback](bool displayed) {
		auto& st = fakeVulkanState();
		std::scoped_lock lock(st.mutex);
		feedback->push_back(displayed);
		st.cv.notify_all();
	});
	const auto submitted = Clock::now();
	native->present();
	native.reset();
	bool correctFeedback;
	{
		std::unique_lock lock(st.mutex);
		correctFeedback = st.cv.wait_for(lock, std::chrono::seconds(3), [&]() { return !feedback->empty(); }) &&
			*feedback == std::vector<bool>{ false } &&
			Clock::now() - submitted >= 900ms;
	}

	bool continued = true;
	unsigned drops = 0;
	std::vector<std::shared_ptr<Indium::Texture>> held;
	for (unsigned frame = 0; frame < 5; ++frame) {
		auto next = layer->nextDrawable();
		if (!next || next->texture() != device->substitute) {
			continued = false;
			break;
		}
		next->setPresentCallback([&](bool displayed) {
			drops += !displayed;
		});
		next->present();
		next->present();
		held.push_back(next->texture());
	}
	// The default time limit is one second. The first undisplayed drawable must not wait past it either.
	bool boundedWaits;
	{
		std::scoped_lock lock(st.mutex);
		boundedWaits = st.longestAcquireWait <= 1000000000ULL;
	}
	std::printf("%s waits for an image keep to the time limit (%.0f ms)\n", boundedWaits ? "PASS" : "FAIL", st.longestAcquireWait / 1e6);
	const bool heldTexturesWereNotReused = device->allocated == 5;
	held.clear();

	const auto started = Clock::now();
	const auto allocatedBefore = device->allocated;
	std::set<std::weak_ptr<Indium::Texture>, std::owner_less<>> textures;
	unsigned frames = 0;
	for (; frames < 60; ++frames) {
		auto next = layer->nextDrawable();
		if (!next || next->texture() != device->substitute) {
			break;
		}
		textures.insert(next->texture());
		next->present();
	}
	const auto elapsed = Clock::now() - started;
	const auto allocations = device->allocated - allocatedBefore;
	const bool paced = frames == 60 && elapsed >= 900ms && elapsed <= 1500ms && textures.size() <= 3 && allocations <= 3;
	std::printf("%s undisplayed pacing: %u frames in %.1f ms, %zu textures (%u new)\n", paced ? "PASS" : "FAIL",
		frames, std::chrono::duration<double, std::milli>(elapsed).count(), textures.size(), allocations);
	const auto shortWait = Clock::now();
	const bool shortTimeout = !layer->nextDrawable(1000000) && Clock::now() - shortWait < 5ms;
	std::printf("%s a 1 ms acquire timeout returns before the next undisplayed frame\n", shortTimeout ? "PASS" : "FAIL");
	Clock::time_point ready;
	{
		std::scoped_lock lock(st.mutex);
		ready = st.acquireFenceReadyAt = Clock::now() + 6ms;
	}
	auto resumed = layer->nextDrawable();
	const auto returned = Clock::now();
	const bool resumedNative = resumed && resumed->texture() != device->substitute && returned >= ready && returned - ready <= 5ms;
	std::printf("%s native recovery during acquire wait, delay %.1f ms\n", resumedNative ? "PASS" : "FAIL",
		std::chrono::duration<double, std::milli>(returned - ready).count());

	// Consume the image and make the next acquisition wait for the WSI itself.
	if (resumed) {
		resumed->present();
	}
	{
		std::scoped_lock lock(st.mutex);
		st.acquireReadyAt = Clock::time_point::max();
	}
	auto offscreen = layer->nextDrawable();
	{
		std::scoped_lock lock(st.mutex);
		ready = st.acquireReadyAt = Clock::now() + 6ms;
	}
	auto acquired = layer->nextDrawable();
	const auto acquiredAt = Clock::now();
	const bool resumedAcquire = offscreen && offscreen->texture() == device->substitute && acquired &&
		acquired->texture() != device->substitute && acquiredAt >= ready && acquiredAt - ready <= 5ms;
	std::printf("%s native recovery during WSI acquisition, delay %.1f ms\n", resumedAcquire ? "PASS" : "FAIL",
		std::chrono::duration<double, std::milli>(acquiredAt - ready).count());
	device->substitute.reset();
	if (!correctFeedback || !continued || drops != 5 || !heldTexturesWereNotReused || !shortTimeout || !boundedWaits || !resumedNative ||
		!resumedAcquire || !paced) {
		std::puts("FAIL timed-out present, offscreen progress or native recovery");
		return 1;
	}
	std::puts("PASS timed-out present reports one drop and rendering can continue");
	return 0;
}

int testPresentWaitSlices(const std::shared_ptr<Indium::Device>& device) {
	using Clock = FakeVulkanState::Clock;
	using namespace std::chrono_literals;
	fakeResetState();
	auto layer = makeTrackedLayer(fakeAllocSurface(), device);
	auto drawable = layer ? layer->nextDrawable() : nullptr;
	if (!drawable) {
		return 1;
	}

	auto& st = fakeVulkanState();
	{
		std::scoped_lock lock(st.mutex);
		st.presentReadyAt = Clock::now() + 16ms;
	}
	auto displayed = std::make_shared<std::optional<bool>>();
	drawable->setPresentCallback([&st, displayed](bool shown) {
		std::scoped_lock lock(st.mutex);
		*displayed = shown;
		st.cv.notify_all();
	});
	drawable->present();
	bool visible;
	{
		std::unique_lock lock(st.mutex);
		const bool called = st.cv.wait_for(lock, 2s, [&]() { return displayed->has_value(); });
		visible = called && **displayed && st.waitEnteredCount < 6;
		std::printf("%s visible feedback: %d wait calls\n", visible ? "PASS" : "FAIL", st.waitEnteredCount);
		st.presentReadyAt = Clock::time_point::max();
	}
	if (!visible) {
		return 1;
	}
	drawable = layer->nextDrawable();
	if (!drawable) {
		return 1;
	}
	auto retired = std::make_shared<std::optional<bool>>();
	int calls;
	{
		std::scoped_lock lock(st.mutex);
		calls = st.waitEnteredCount;
	}
	drawable->setPresentCallback([&st, retired](bool shown) {
		std::scoped_lock lock(st.mutex);
		*retired = !shown;
		st.cv.notify_all();
	});
	drawable->present();
	{
		std::unique_lock lock(st.mutex);
		if (!st.cv.wait_for(lock, 2s, [&]() { return st.waitEnteredCount > calls; })) {
			return 1;
		}
	}
	const auto started = Clock::now();
	layer->setFramebufferSize(128, 128);
	auto resized = layer->nextDrawable();
	const auto elapsed = Clock::now() - started;
	std::unique_lock lock(st.mutex);
	const bool ok = st.cv.wait_for(lock, 2s, [&]() { return retired->has_value(); }) && **retired && resized &&
		resized->texture()->width() == 128 && elapsed < 20ms && st.longestPresentWait <= 4000000;
	std::printf("%s replacement during present wait: %.1f ms, longest slice %.1f ms\n", ok ? "PASS" : "FAIL",
		std::chrono::duration<double, std::milli>(elapsed).count(), st.longestPresentWait / 1e6);
	return !ok;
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
		auto device = std::make_shared<PresentTestDevice>(fakeDispatchable<VkPhysicalDevice>(0x5678));
		weakDevice = device;
		failures += testWaiterDropsLastLayerRef(device);
		failures += testTwoQueuedPresentsFirstDropsLastLayerRef(device);
		failures += testResizeKeepsSurfaceAcrossOldSwapchainTeardown(device);
		failures += testPendingAcquireTimeoutTeardown(device);
		failures += testMakeFailurePathsLeaveSurfaceAndSkipCallback(device);
		failures += testFourArgCompatibility(device);
		failures += testTimedOutPresentReleasesDrawable(device);
		failures += testRetiringSwapchainDiscardsPendingFeedback(device);
		failures += testPresentWaitSlices(device);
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
