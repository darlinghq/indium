// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of force-not-checked-load.metallib (see shadersrc/force-not-checked-load.ll), which calls
// mtl.force_not_checked.load.<type>.p<N> without testing it. Each call is a plain load of the type from the
// address (a quirk, see lowerForceNotCheckedLoads in iridium's air.cpp), and the function counts as defined.
// Prints SKIP and exits 0 without a Vulkan device.

#include "force-not-checked-load.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

constexpr uint32_t threads = 8;

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		std::printf("device: %s\n", device->name().c_str());
		// the bounded wait lets the thread see the flag even if the wakeup comes before it waits
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(100000000);
			}
		});
		auto queue = device->newCommandQueue();
		auto library = device->newLibrary(force_not_checked_load_metallib, force_not_checked_load_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("force_not_checked"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<uint64_t> in64(threads);
				std::vector<float> cf(threads), inv(threads * 2);
				for (uint32_t t = 0; t < threads; ++t) {
					in64[t] = (uint64_t(0xabc0 + t) << 36) | (0x1234567u * t);
					cf[t] = 0.25f * float(t) - 1.0f;
					inv[2 * t] = float(t) + 0.5f;
					inv[2 * t + 1] = -float(t);
				}
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto in64Buffer = device->newBuffer(in64.data(), in64.size() * 8, shared);
				auto cfBuffer = device->newBuffer(cf.data(), cf.size() * 4, shared);
				auto invBuffer = device->newBuffer(inv.data(), inv.size() * 4, shared);
				std::vector<uint8_t> unset(threads * 8, 0xee);
				auto out64 = device->newBuffer(unset.data(), threads * 8, shared);
				auto outf = device->newBuffer(unset.data(), threads * 4, shared);
				std::vector<uint8_t> unsetv(threads * 8, 0xee);
				auto outv = device->newBuffer(unsetv.data(), threads * 8, shared);
				auto flags = device->newBuffer(unset.data(), threads * 4, shared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(in64Buffer, 0, 0);
				encoder->setBuffer(cfBuffer, 0, 1);
				encoder->setBuffer(invBuffer, 0, 2);
				encoder->setBuffer(out64, 0, 3);
				encoder->setBuffer(outf, 0, 4);
				encoder->setBuffer(outv, 0, 5);
				encoder->setBuffer(flags, 0, 6);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				const auto* r64 = static_cast<const uint64_t*>(out64->contents());
				const auto* rf = static_cast<const float*>(outf->contents());
				const auto* rv = static_cast<const float*>(outv->contents());
				const auto* rflag = static_cast<const uint32_t*>(flags->contents());
				for (uint32_t t = 0; t < threads; ++t) {
					std::string thread = "thread " + std::to_string(t) + ": ";
					report(r64[t] == in64[t], thread + "load.i64.p1 loads the 64-bit value");
					report(rf[t] == cf[t], thread + "load.f32.p2 loads the float from constant memory");
					report(rv[2 * t] == inv[2 * t] && rv[2 * t + 1] == inv[2 * t + 1], thread + "load.v2f32.p1 loads the float2");
					report(rflag[t] == 1, thread + "the function counts as defined");
				}
			} catch (const std::exception& e) {
				report(false, std::string("exception: ") + e.what());
			}
		}

		keepPollingDevice = false;
		devicePollingThread.join();
	}

	Indium::finit();
	return failures == 0 ? 0 : 1;
}
