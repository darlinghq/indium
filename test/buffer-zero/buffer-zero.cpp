// Copyright (C) 2026 Lubos Dolezel
//
// A new buffer, and the memory of a new heap, is zero-filled, also when the memory held something else
// before: each round writes a pattern into a resource, releases it and checks the next one of the same
// size, which the memory pool places in the same range. Private memory is read back through a blit.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

using namespace Indium;

namespace {

unsigned failures = 0;

constexpr auto privateOptions = ResourceOptions::StorageModePrivate | ResourceOptions::CPUCacheModeDefaultCache;
constexpr auto sharedOptions = ResourceOptions::StorageModeShared | ResourceOptions::CPUCacheModeDefaultCache;
constexpr auto managedOptions = ResourceOptions::StorageModeManaged | ResourceOptions::CPUCacheModeDefaultCache;

// Reads the buffer back through the GPU, checks it is all zero, then leaves a pattern in it.
void checkAndDirty(Device& device, CommandQueue& queue, const std::shared_ptr<Buffer>& buffer, const char* what, size_t size) {
	if (!buffer) {
		std::printf("FAIL %s %zu: no buffer\n", what, size);
		++failures;
		return;
	}
	auto readback = device.newBuffer(size, sharedOptions);
	std::memset(readback->contents(), 0xff, size);
	auto commandBuffer = queue.commandBuffer();
	auto blit = commandBuffer->blitCommandEncoder();
	blit->copy(buffer, 0, readback, 0, size);
	blit->fillBuffer(buffer, Range<size_t> { 0, size }, 0x5a);
	blit->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();

	auto bytes = static_cast<const uint8_t*>(readback->contents());
	for (size_t i = 0; i < size; ++i) {
		if (bytes[i] != 0) {
			std::printf("FAIL %s %zu: byte %zu is 0x%02x\n", what, size, i, bytes[i]);
			++failures;
			return;
		}
	}
	std::printf("PASS %s %zu\n", what, size);
}

}

int main() {
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	if (!device) {
		std::printf("SKIP no device\n");
		return 0;
	}
	std::atomic<bool> keepPolling { true };
	std::thread pollingThread([device, &keepPolling]() {
		while (keepPolling) {
			device->pollEvents(UINT64_MAX);
		}
	});
	auto queue = device->newCommandQueue();

	// small and pooled, pooled, and dedicated; an odd length too
	for (size_t size: { size_t(64), size_t(1003), size_t(65536), size_t(6) << 20 }) {
		for (int round = 0; round < 3; ++round) {
			// fillBuffer and copy take multiples of four
			size_t checked = size & ~size_t(3);
			checkAndDirty(*device, *queue, device->newBuffer(size, sharedOptions), "shared", checked);
			checkAndDirty(*device, *queue, device->newBuffer(size, managedOptions), "managed", checked);
			checkAndDirty(*device, *queue, device->newBuffer(size, privateOptions), "private", checked);
		}
	}

	for (auto storageMode: { StorageMode::Shared, StorageMode::Private }) {
		for (auto type: { HeapType::Automatic, HeapType::Placement }) {
			for (int round = 0; round < 3; ++round) {
				HeapDescriptor descriptor;
				descriptor.size = 1 << 20;
				descriptor.storageMode = storageMode;
				descriptor.type = type;
				auto heap = device->newHeap(descriptor);
				if (!heap) {
					std::printf("FAIL heap: none\n");
					return 1;
				}
				auto options = storageMode == StorageMode::Shared ? sharedOptions : privateOptions;
				auto buffer = type == HeapType::Automatic ? heap->newBuffer(1 << 19, options) : heap->newBuffer(1 << 19, options, 0);
				checkAndDirty(*device, *queue, buffer, storageMode == StorageMode::Shared ? "shared heap" : "private heap", 1 << 19);
			}
		}
	}

	keepPolling = false;
	device->wakeupEventLoop();
	pollingThread.join();

	std::printf("%u failures\n", failures);
	Indium::finit();
	return failures ? 1 : 0;
}
