// An event loop that polls while work is pending sleeps instead of spinning, still delivers a completion that is not the
// oldest pending one, and still ends a poll on a wakeup.
//
// The pending work here is a timeline semaphore that the test signals from the host, registered with the event loop the
// way a command buffer's completion is.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <pthread.h>
#include <thread>
#include <unistd.h>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

// Waits up to five seconds for `flag`.
bool waitFor(const std::atomic<bool>& flag) {
	for (int i = 0; i < 500 && !flag.load(); ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return flag.load();
}

VkSemaphore timelineSemaphore(VkDevice device) {
	VkSemaphoreTypeCreateInfo type {};
	type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo create {};
	create.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	create.pNext = &type;
	VkSemaphore semaphore = VK_NULL_HANDLE;
	if (Indium::DynamicVK::vkCreateSemaphore(device, &create, nullptr, &semaphore) != VK_SUCCESS) {
		std::printf("FAIL vkCreateSemaphore\n");
		_exit(1);
	}
	return semaphore;
}

void signal(VkDevice device, VkSemaphore semaphore, uint64_t value) {
	VkSemaphoreSignalInfo info {};
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
	info.semaphore = semaphore;
	info.value = value;
	Indium::DynamicVK::vkSignalSemaphore(device, &info);
}

double cpuSeconds(clockid_t clock) {
	timespec ts {};
	clock_gettime(clock, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

}

int main() {
	// a test that hangs must still end
	std::thread([]() {
		std::this_thread::sleep_for(std::chrono::seconds(60));
		std::printf("FAIL timed out\n");
		std::fflush(stdout);
		_exit(1);
	}).detach();

	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		auto privateDevice = std::static_pointer_cast<Indium::PrivateDevice>(device);
		VkDevice vkDevice = privateDevice->device();
		VkSemaphore first = timelineSemaphore(vkDevice);
		VkSemaphore second = timelineSemaphore(vkDevice);

		std::atomic<bool> keepPolling { true };
		std::atomic<bool> loopEnded { false };
		std::thread loop([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
			loopEnded = true;
		});
		clockid_t loopClock;
		if (pthread_getcpuclockid(loop.native_handle(), &loopClock) != 0) {
			std::printf("FAIL pthread_getcpuclockid\n");
			_exit(1);
		}

		// half a second with one completion pending
		std::atomic<bool> firstDone { false };
		privateDevice->waitForSemaphore(first, 1, [&]() { firstDone = true; });
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		const double cpuBefore = cpuSeconds(loopClock);
		const auto wallBefore = std::chrono::steady_clock::now();
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		const double cpu = cpuSeconds(loopClock) - cpuBefore;
		const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallBefore).count();
		std::printf("     the polling thread used %.1f ms of CPU time in %.1f ms\n", cpu * 1e3, wall * 1e3);
		report(!firstDone && cpu < wall / 4, "a poll with work pending sleeps (under a quarter of the time on the CPU)");
		signal(vkDevice, first, 1);
		report(waitFor(firstDone), "the pending completion is delivered");

		// a completion that is not the oldest pending one
		std::atomic<bool> laterDone { false };
		privateDevice->waitForSemaphore(first, 2, nullptr);
		privateDevice->waitForSemaphore(second, 1, [&]() { laterDone = true; });
		signal(vkDevice, second, 1);
		report(waitFor(laterDone), "a completion is delivered while an older one is still pending");

		// a wakeup while work is pending
		keepPolling = false;
		device->wakeupEventLoop();
		report(waitFor(loopEnded), "a wakeup ends a poll while work is pending");
		loop.join();

		signal(vkDevice, first, 2);
		device->pollEvents(0);
		Indium::DynamicVK::vkDestroySemaphore(vkDevice, first, nullptr);
		Indium::DynamicVK::vkDestroySemaphore(vkDevice, second, nullptr);
	}

	Indium::finit();

	std::fflush(stdout);
	return failures ? 1 : 0;
}
