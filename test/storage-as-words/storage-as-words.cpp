// Copyright (C) 2026 Lubos Dolezel
//
// Distributed under the terms in the LICENSE file at the root of this repository.

#include "storage-as-words.h"
#include "expected.h"

#include <indium/indium.hpp>

#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#ifndef ENABLE_VALIDATION
	#define ENABLE_VALIDATION (!!getenv("INDIUM_TEST_VALIDATION"))
#endif

static bool run(Indium::Device* device, Indium::Library* library, const Case& test) {
	std::vector<Block> in;
	std::vector<uint32_t> indices;
	for (size_t i = 0; i < threadCount; ++i) {
		in.push_back(inputOf(i));
		indices.push_back(indexOf(i));
	}
	std::vector<Block> poison(threadCount);
	std::memset(poison.data(), 0x5a, sizeof(Block) * threadCount);

	auto options = Indium::ResourceOptions::StorageModeShared;
	auto outBuffer = device->newBuffer(poison.data(), sizeof(Block) * threadCount, options);
	auto inBuffer = device->newBuffer(in.data(), sizeof(Block) * threadCount, options);
	auto indexBuffer = device->newBuffer(indices.data(), sizeof(uint32_t) * threadCount, options);

	auto pipeline = device->newComputePipelineState(library->newFunction(test.kernel));
	auto commandBuffer = device->newCommandQueue()->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(outBuffer, 0, 0);
	encoder->setBuffer(inBuffer, 0, 1);
	encoder->setBuffer(indexBuffer, 0, 2);
	encoder->dispatchThreads(Indium::Size { threadCount, 1, 1 }, Indium::Size { 8, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();

	bool ok = true;
	auto out = static_cast<const Block*>(outBuffer->contents());
	for (size_t i = 0; i < threadCount; ++i) {
		auto expected = test.expected(i);
		if (std::memcmp(&expected, &out[i], sizeof(Block)) != 0) {
			std::cerr << test.kernel << ": thread " << i << " has a wrong result" << std::endl;
			ok = false;
		}
	}
	std::cout << (ok ? "PASS: " : "FAIL: ") << test.kernel << std::endl;
	return ok;
}

int main() {
	Indium::init(nullptr, 0, ENABLE_VALIDATION);
	bool ok = true;
	{
		auto device = Indium::createSystemDefaultDevice();
		bool keepPollingDevice = true;
		std::thread devicePollingThread([device, &keepPollingDevice]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		try {
			auto library = device->newLibrary(storage_as_words, storage_as_words_len);
			for (const auto& test: cases) {
				ok = run(device.get(), library.get(), test) && ok;
			}
		} catch (const std::exception& e) {
			std::cerr << "FAIL: " << e.what() << std::endl;
			ok = false;
		}
		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}
	Indium::finit();
	return ok ? 0 : 1;
}
