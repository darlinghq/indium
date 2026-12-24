// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of min-max-intrinsics.metallib once and checks what the LLVM minimum, maximum and absolute value
// intrinsics gave for operands that include NaN, zeros of both signs and negative integers (see the README for the
// buffer layout).
// Prints SKIP and exits 0 without a Vulkan device.

#include "min-max-intrinsics.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

constexpr uint16_t halfOne = 0x3c00, halfTwo = 0x4000, halfThree = 0x4200, halfNaN = 0x7e00;

bool isHalfNaN(uint16_t bits) {
	return (bits & 0x7c00) == 0x7c00 && (bits & 0x03ff) != 0;
}

// Checks one float result: `NAN` expects any NaN; a zero with `signMatters` expects that zero's sign too.
bool expectFloat(float got, float want, bool signMatters, const std::string& what) {
	bool ok;
	if (std::isnan(want)) {
		ok = std::isnan(got);
	} else {
		ok = got == want && (!signMatters || std::signbit(got) == std::signbit(want));
	}
	if (!ok) {
		std::printf("  %s: got %g (sign %d), expected %g (sign %d)\n", what.c_str(), got, std::signbit(got), want, std::signbit(want));
	}
	return ok;
}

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
		auto library = device->newLibrary(min_max_intrinsics_metallib, min_max_intrinsics_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("min_max"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}

				const float nan = std::numeric_limits<float>::quiet_NaN();
				float fin[8] = { 1.0f, 2.0f, nan, 3.0f, -0.0f, 0.0f, 0.0f, -0.0f };
				uint16_t hin[4] = { halfOne, halfNaN, halfTwo, halfThree };
				int32_t iin[2] = { -5, 3 };
				int16_t sin[2] = { -5, 3 };
				auto shared = Indium::ResourceOptions::StorageModeShared;
				auto finBuffer = device->newBuffer(fin, sizeof(fin), shared);
				auto foutBuffer = device->newBuffer(24 * sizeof(float), shared);
				auto hinBuffer = device->newBuffer(hin, sizeof(hin), shared);
				auto houtBuffer = device->newBuffer(8 * sizeof(uint16_t), shared);
				auto iinBuffer = device->newBuffer(iin, sizeof(iin), shared);
				auto ioutBuffer = device->newBuffer(5 * sizeof(int32_t), shared);
				auto sinBuffer = device->newBuffer(sin, sizeof(sin), shared);
				auto soutBuffer = device->newBuffer(5 * sizeof(int16_t), shared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				size_t index = 0;
				for (auto& buffer: { finBuffer, foutBuffer, hinBuffer, houtBuffer, iinBuffer, ioutBuffer, sinBuffer, soutBuffer }) {
					encoder->setBuffer(buffer, 0, index++);
				}
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				float fout[24];
				std::memcpy(fout, foutBuffer->contents(), sizeof(fout));
				const char* names[6] = { "minnum", "maxnum", "minimum", "maximum", "minimumnum", "maximumnum" };
				// per pair: the expected results, and whether the sign of a zero result is defined
				const float want[4][6] = {
					{ 1.0f, 2.0f, 1.0f, 2.0f, 1.0f, 2.0f },
					{ 3.0f, 3.0f, nan, nan, 3.0f, 3.0f },
					{ 0.0f, 0.0f, -0.0f, 0.0f, -0.0f, 0.0f },
					{ 0.0f, 0.0f, -0.0f, 0.0f, -0.0f, 0.0f },
				};
				const bool signMatters[6] = { false, false, true, true, true, true };
				const char* pairs[4] = { "(1, 2)", "(NaN, 3)", "(-0, +0)", "(+0, -0)" };
				for (size_t k = 0; k < 6; ++k) {
					bool ok = true;
					for (size_t i = 0; i < 4; ++i) {
						ok = expectFloat(fout[6 * i + k], want[i][k], signMatters[k], std::string(names[k]) + pairs[i]) && ok;
					}
					report(ok, std::string("llvm.") + names[k] + ".f32");
				}

				uint16_t hout[8];
				std::memcpy(hout, houtBuffer->contents(), sizeof(hout));
				std::printf("  halves: %04x %04x %04x %04x %04x %04x %04x %04x\n", hout[0], hout[1], hout[2], hout[3], hout[4], hout[5], hout[6], hout[7]);
				report(hout[0] == halfOne && hout[1] == halfThree, "llvm.minnum.v2f16");
				report(hout[2] == halfTwo && hout[3] == halfThree, "llvm.maxnum.v2f16");
				report(hout[4] == halfOne && isHalfNaN(hout[5]), "llvm.minimum.v2f16");
				report(hout[6] == halfTwo && isHalfNaN(hout[7]), "llvm.maximum.v2f16");

				int32_t iout[5];
				std::memcpy(iout, ioutBuffer->contents(), sizeof(iout));
				std::printf("  i32: %d %d %d %d %d\n", iout[0], iout[1], iout[2], iout[3], iout[4]);
				report(iout[0] == -5 && iout[1] == 3, "llvm.smin.i32 and llvm.smax.i32");
				report(iout[2] == 3 && iout[3] == -5, "llvm.umin.i32 and llvm.umax.i32");
				report(iout[4] == 5, "llvm.abs.i32");

				int16_t sout[5];
				std::memcpy(sout, soutBuffer->contents(), sizeof(sout));
				std::printf("  i16: %d %d %d %d %d\n", sout[0], sout[1], sout[2], sout[3], sout[4]);
				report(sout[0] == -5 && sout[1] == 3, "llvm.smin.i16 and llvm.smax.i16");
				report(sout[2] == 3 && sout[3] == -5, "llvm.umin.i16 and llvm.umax.i16");
				report(sout[4] == 5, "llvm.abs.i16");
			} catch (const std::exception& e) {
				report(false, e.what());
			}
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
