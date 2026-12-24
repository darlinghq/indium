// Copyright (C) 2026 Lubos Dolezel
//
// Runs the kernel of integer-saturation.metallib (see shadersrc/integer-saturation.ll) in one thread and checks
// absdiff, addsat and subsat of scalars and vectors of 8, 16, 32 and 64-bit integers, LLVM's saturating intrinsics,
// llvm.memset in device and threadgroup memory and llvm.assume against what the Metal Shading Language specification
// and the LLVM language reference define. Prints SKIP and exits 0 without a Vulkan device.

#include "integer-saturation.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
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

// the exact results, clamped to the type's range (addsat, subsat) or as the unsigned type of the width (absdiff)
template<typename T>
T saturate(__int128 exact) {
	if (exact < static_cast<__int128>(std::numeric_limits<T>::min())) {
		return std::numeric_limits<T>::min();
	}
	if (exact > static_cast<__int128>(std::numeric_limits<T>::max())) {
		return std::numeric_limits<T>::max();
	}
	return static_cast<T>(exact);
}

template<typename T>
T addSat(T x, T y) {
	return saturate<T>(static_cast<__int128>(x) + y);
}

template<typename T>
T subSat(T x, T y) {
	return saturate<T>(static_cast<__int128>(x) - y);
}

template<typename T>
uint64_t absDiff(T x, T y) {
	__int128 d = static_cast<__int128>(x) - y;
	return static_cast<uint64_t>(d < 0 ? -d : d);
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
		auto library = device->newLibrary(integer_saturation_metallib, integer_saturation_metallib_len);
		report(library != nullptr, "the library loads");

		if (library) {
			try {
				auto pipeline = device->newComputePipelineState(library->newFunction("integer_saturation"));
				if (!pipeline) {
					throw std::runtime_error("the pipeline was not created");
				}
				std::vector<uint32_t> in(48, 0);
				const uint32_t ux[] = { 0x12345, 0xffffff00u, 0x80000000u, 7 };
				const uint32_t uy[] = { 0x23456, 0x00000200u, 0x80000000u, 0xffffffffu };
				const int32_t sx[] = { INT32_MIN, INT32_MAX, -5 };
				const int32_t sy[] = { INT32_MAX, 3, 9 };
				const int8_t c[] = { -128, 100 };
				const int8_t d[] = { 127, 50 };
				const uint16_t e[] = { 0, 65535, 1000 };
				const uint16_t f[] = { 65535, 1, 40000 };
				const int64_t gx[] = { INT64_MIN, INT64_MAX, -1, 5 };
				const int64_t gy[] = { INT64_MAX, 1, INT64_MIN, -7 };
				for (int i = 0; i < 4; ++i) {
					in[i] = ux[i];
					in[4 + i] = uy[i];
				}
				for (int i = 0; i < 3; ++i) {
					in[8 + i] = uint32_t(sx[i]);
					in[11 + i] = uint32_t(sy[i]);
					in[18 + i] = e[i];
					in[21 + i] = f[i];
				}
				for (int i = 0; i < 2; ++i) {
					in[14 + i] = uint32_t(int32_t(c[i]));
					in[16 + i] = uint32_t(int32_t(d[i]));
				}
				std::memcpy(&in[32], gx, sizeof(gx));
				std::memcpy(&in[40], gy, sizeof(gy));

				std::vector<uint32_t> unset(72, 0xeeeeeeee);
				std::vector<uint8_t> memory(64, 0xee);
				auto inBuffer = device->newBuffer(in.data(), in.size() * 4, Indium::ResourceOptions::StorageModeShared);
				auto outBuffer = device->newBuffer(unset.data(), unset.size() * 4, Indium::ResourceOptions::StorageModeShared);
				auto memBuffer = device->newBuffer(memory.data(), memory.size(), Indium::ResourceOptions::StorageModeShared);

				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setBuffer(inBuffer, 0, 0);
				encoder->setBuffer(outBuffer, 0, 1);
				encoder->setBuffer(memBuffer, 0, 2);
				encoder->setThreadgroupMemoryLength(16, 0);
				encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();

				std::vector<uint32_t> out(unset.size());
				std::memcpy(out.data(), outBuffer->contents(), out.size() * 4);
				std::memcpy(memory.data(), memBuffer->contents(), memory.size());

				bool unsigned32 = true, signed32 = true, chars = true, shorts = true, longs = true;
				for (int i = 0; i < 4; ++i) {
					unsigned32 = unsigned32 && out[i] == uint32_t(absDiff(ux[i], uy[i])) && out[4 + i] == addSat(ux[i], uy[i])
						&& out[8 + i] == subSat(ux[i], uy[i]) && out[12 + i] == subSat(uy[i], ux[i]) && out[16 + i] == addSat(uy[i], ux[i]);
				}
				for (int i = 0; i < 3; ++i) {
					signed32 = signed32 && out[20 + i] == uint32_t(absDiff(sx[i], sy[i])) && out[23 + i] == uint32_t(addSat(sx[i], sy[i]))
						&& out[26 + i] == uint32_t(subSat(sx[i], sy[i])) && out[29 + i] == uint32_t(addSat(sy[i], sx[i]))
						&& out[32 + i] == uint32_t(subSat(sy[i], sx[i]));
					uint16_t ue = e[i], uf = f[i];
					shorts = shorts && out[41 + i] == uint32_t(absDiff(ue, uf)) && out[44 + i] == subSat(ue, uf)
						&& out[47 + i] == uint32_t(int32_t(subSat(int16_t(ue), int16_t(uf))));
				}
				for (int i = 0; i < 2; ++i) {
					chars = chars && out[35 + i] == uint32_t(uint8_t(absDiff(c[i], d[i]))) && out[37 + i] == uint32_t(int32_t(addSat(c[i], d[i])))
						&& out[39 + i] == subSat(uint8_t(c[i]), uint8_t(d[i]));
				}
				for (int i = 0; i < 4; ++i) {
					uint64_t diff, sum;
					std::memcpy(&diff, &out[50 + 2 * i], 8);
					std::memcpy(&sum, &out[58 + 2 * i], 8);
					longs = longs && diff == absDiff(gx[i], gy[i]) && sum == uint64_t(addSat(gx[i], gy[i]));
				}
				report(unsigned32, "absdiff, addsat, subsat, llvm.usub.sat and llvm.uadd.sat of uint4");
				report(signed32, "absdiff, addsat, subsat, llvm.sadd.sat and llvm.ssub.sat of int3, at the extremes");
				report(chars, "absdiff and addsat of char2, subsat of uchar2");
				report(shorts, "absdiff and subsat of ushort3, llvm.ssub.sat of short3");
				report(longs, "absdiff of long4 (no overflow), llvm.sadd.sat of long4");
				report(out[66] == subSat(ux[0], uy[0]), "llvm.usub.sat of a scalar, after an llvm.assume");

				bool fill = memory[0] == 0xee && memory[8] == 0xee && memory[60] == 0xee;
				for (int i = 1; i < 8; ++i) {
					fill = fill && memory[i] == uint8_t(ux[0]);
				}
				for (int i = 16; i < 48; ++i) {
					fill = fill && memory[i] == 0;
				}
				for (int i = 48; i < 60; ++i) {
					fill = fill && memory[i] == 0x5a;
				}
				for (int i = 9; i < 16; ++i) {
					fill = fill && memory[i] == 0xee;
				}
				report(fill, "llvm.memset of device memory: odd length and offset with a run-time byte, words of zeros and of a pattern");
				report(out[67] == 0x3f3f3f3fu && out[68] == 0x3f3f3f3fu && out[69] == 0x3f3f3f3fu && out[70] == 0x3f3f3f3fu, "llvm.memset of threadgroup memory");
				if (failures) {
					for (size_t i = 0; i < out.size(); ++i) {
						std::printf(" %08x%s", out[i], i % 8 == 7 ? "\n" : "");
					}
					std::printf("\n");
				}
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
