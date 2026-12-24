// Runs kernels that call llvm.memcpy on a device and checks the values they copy. The kernels are built in memory,
// as in test/air-memcpy, which checks the translation: here what the copy does is checked, for copies between device
// memory and the kernel's own memory, from a pointer that is not aligned to what the copied value needs, and of
// structures with 8 and 16-bit members, between the kernel's own variables and from and to device memory.

#include "module-builder.hpp"

#include <indium/indium.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

// Runs the kernel in one thread with the buffers at the indices 0, 1, ...; they hold the bytes after the run.
bool run(Indium::Device& device, const std::vector<uint8_t>& container, std::vector<std::vector<uint8_t>>& buffers, const char* what) {
	auto library = device.newLibrary(container.data(), container.size());
	auto function = library ? library->newFunction("kernelMain") : nullptr;
	auto pipeline = function ? device.newComputePipelineState(function) : nullptr;
	if (!pipeline) {
		std::printf("     %s: the kernel did not load\n", what);
		return false;
	}
	std::vector<std::shared_ptr<Indium::Buffer>> gpu;
	for (const auto& bytes: buffers) {
		gpu.push_back(device.newBuffer(bytes.data(), bytes.size(), Indium::ResourceOptions::StorageModeShared));
	}
	auto queue = device.newCommandQueue();
	auto commands = queue->commandBuffer();
	auto encoder = commands->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	for (size_t i = 0; i < gpu.size(); ++i) {
		encoder->setBuffer(gpu[i], 0, i);
	}
	encoder->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
	encoder->endEncoding();
	commands->commit();
	commands->waitUntilCompleted();
	for (size_t i = 0; i < gpu.size(); ++i) {
		std::memcpy(buffers[i].data(), gpu[i]->contents(), buffers[i].size());
	}
	return true;
}

template<typename T>
std::vector<uint8_t> bytesOf(std::initializer_list<T> values) {
	std::vector<uint8_t> bytes(values.size() * sizeof(T));
	std::memcpy(bytes.data(), values.begin(), bytes.size());
	return bytes;
}

} // namespace

int main() {
	Indium::init(nullptr, 0, false);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}
		auto device = Indium::createSystemDefaultDevice();
		bool keepPolling = true;
		std::thread pollingThread([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		{
			// device memory to a structure of a vector and two integers, read back through its members
			ModuleBuilder mb;
			auto k = mb.beginKernel(3);
			auto local = mb.dynamicSlot(LLVMArrayType(mb.pairStruct, 2), 2);
			auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
			mb.emitMemcpyCall(fn, local, LLVMGetParam(k, 0), 24, 16, 16);
			LLVMValueRef vecIndex[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
			LLVMValueRef intsIndex[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
			auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairStruct, local, vecIndex, 2, ""), "vec");
			auto ints = LLVMBuildLoad2(mb.b, mb.v2i32, LLVMBuildGEP2(mb.b, mb.pairStruct, local, intsIndex, 2, ""), "ints");
			LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 1));
			LLVMBuildStore(mb.b, ints, mb.byteOffset(LLVMGetParam(k, 1), 16));
			std::vector<std::vector<uint8_t>> buffers { bytesOf<float>({ 1.5f, 2.5f, 3.5f, 4.5f }), std::vector<uint8_t>(24, 0xee) , std::vector<uint8_t>(4, 0) };
			auto source = buffers[0];
			source.resize(24);
			const int32_t ints24[2] = { 7, -9 };
			std::memcpy(source.data() + 16, ints24, 8);
			buffers[0] = source;
			bool ran = run(*device, mb.finishKernelContainer(3), buffers, "device memory to a structure");
			report(ran && buffers[1] == source, "device memory to a structure of a vector and two integers");
		}

		{
			// the structure to device memory, built from constants
			ModuleBuilder mb;
			auto k = mb.beginKernel(2);
			auto local = mb.dynamicSlot(LLVMArrayType(mb.pairStruct, 2), 1);
			LLVMValueRef vecIndex[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
			LLVMValueRef intsIndex[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
			LLVMValueRef floats[] = { LLVMConstReal(mb.f32, 1), LLVMConstReal(mb.f32, 2), LLVMConstReal(mb.f32, 3), LLVMConstReal(mb.f32, 4) };
			LLVMBuildStore(mb.b, LLVMConstVector(floats, 4), LLVMBuildGEP2(mb.b, mb.pairStruct, local, vecIndex, 2, ""));
			LLVMValueRef words[] = { LLVMConstInt(mb.i32, 11, 0), LLVMConstInt(mb.i32, 22, 0) };
			LLVMBuildStore(mb.b, LLVMConstVector(words, 2), LLVMBuildGEP2(mb.b, mb.pairStruct, local, intsIndex, 2, ""));
			auto fn = mb.declareMemcpy("llvm.memcpy.p1.p0.i64", 1, 0);
			mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), local, 24, 16, 16);
			std::vector<std::vector<uint8_t>> buffers { std::vector<uint8_t>(24, 0xee) , std::vector<uint8_t>(4, 0) };
			bool ran = run(*device, mb.finishKernelContainer(2), buffers, "a structure to device memory");
			std::vector<uint8_t> expected = bytesOf<float>({ 1, 2, 3, 4 });
			const int32_t expectedInts[2] = { 11, 22 };
			expected.resize(24);
			std::memcpy(expected.data() + 16, expectedInts, 8);
			report(ran && buffers[0] == expected, "a structure of a vector and two integers to device memory");
		}

		{
			// Two words from byte 4 of a buffer: the pointer is 4-aligned, so a load that declared more would be wrong
			// (the translation test has the same copy as an i64, which it refuses).
			ModuleBuilder mb;
			auto k = mb.beginKernel(3);
			auto local = mb.dynamicSlot(LLVMArrayType(mb.v2i32, 2), 2);
			auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
			mb.emitMemcpyCall(fn, local, mb.byteOffset(LLVMGetParam(k, 0), 4), 8, 8, 4);
			LLVMBuildStore(mb.b, LLVMBuildLoad2(mb.b, mb.v2i32, local, "words"), LLVMGetParam(k, 1));
			std::vector<std::vector<uint8_t>> buffers { bytesOf<uint32_t>({ 0x11111111, 0x22222222, 0x33333333, 0x44444444 }), std::vector<uint8_t>(8, 0xee) , std::vector<uint8_t>(4, 0) };
			bool ran = run(*device, mb.finishKernelContainer(3), buffers, "two words from byte 4");
			report(ran && buffers[1] == bytesOf<uint32_t>({ 0x22222222, 0x33333333 }), "two words from byte 4 of a buffer");
		}

		{
			// structures with 8 and 16-bit members, copied between two of the kernel's own variables, partly
			ModuleBuilder mb;
			auto k = mb.beginKernel(2);
			LLVMTypeRef fields[] = { mb.i16, mb.i16, mb.i8, mb.i8, mb.i16 };
			auto type = LLVMStructTypeInContext(mb.c, fields, 5, 0);
			auto src = mb.dynamicSlot(LLVMArrayType(type, 2), 1);
			auto dst = mb.dynamicSlot(LLVMArrayType(type, 2), 1);
			auto member = [&](LLVMValueRef base, int index) {
				LLVMValueRef idx[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, index, 0) };
				return LLVMBuildGEP2(mb.b, type, base, idx, 2, "");
			};
			LLVMBuildStore(mb.b, LLVMConstInt(mb.i16, 0x1234, 0), member(src, 0));
			LLVMBuildStore(mb.b, LLVMConstInt(mb.i16, 0x5678, 0), member(src, 1));
			LLVMBuildStore(mb.b, LLVMConstInt(mb.i8, 0x9a, 0), member(src, 2));
			LLVMBuildStore(mb.b, LLVMConstInt(mb.i8, 0xbc, 0), member(src, 3));
			LLVMBuildStore(mb.b, LLVMConstInt(mb.i16, 0xdef0, 0), member(src, 4));
			LLVMBuildStore(mb.b, LLVMConstInt(mb.i16, 0, 0), member(dst, 4));
			auto fn = mb.declareMemcpy("llvm.memcpy.p0.p0.i64", 0, 0);
			// the first four members, 6 bytes, so the copy goes member by member
			mb.emitMemcpyCall(fn, dst, src, 6);
			auto widen = [&](LLVMTypeRef narrow, int index) {
				return LLVMBuildZExt(mb.b, LLVMBuildLoad2(mb.b, narrow, member(dst, index), ""), mb.i32, "");
			};
			for (int i = 0; i < 5; ++i) {
				LLVMBuildStore(mb.b, widen(i == 2 || i == 3 ? mb.i8 : mb.i16, i), mb.byteOffset(LLVMGetParam(k, 0), 4 * i));
			}
			std::vector<std::vector<uint8_t>> buffers { std::vector<uint8_t>(20, 0xee) , std::vector<uint8_t>(4, 0) };
			bool ran = run(*device, mb.finishKernelContainer(2), buffers, "narrow members");
			report(ran && buffers[0] == bytesOf<uint32_t>({ 0x1234, 0x5678, 0x9a, 0xbc, 0 }), "8 and 16-bit members are copied, and the ones past the length are not");
		}

		{
			// structures with 8 and 16-bit members, from device memory into the kernel's own variable and back
			ModuleBuilder mb;
			auto k = mb.beginKernel(3);
			LLVMTypeRef fields[] = { mb.i16, mb.i16, mb.i8, mb.i8, mb.i16 };
			auto type = LLVMStructTypeInContext(mb.c, fields, 5, 0);
			auto local = mb.dynamicSlot(LLVMArrayType(type, 2), 2);
			mb.emitMemcpyCall(mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1), local, LLVMGetParam(k, 0), 8, 2, 2);
			mb.emitMemcpyCall(mb.declareMemcpy("llvm.memcpy.p1.p0.i64", 1, 0), LLVMGetParam(k, 1), local, 8, 2, 2);
			std::vector<std::vector<uint8_t>> buffers {
				bytesOf<uint16_t>({ 0x1234, 0x5678, 0xbc9a, 0xdef0 }), std::vector<uint8_t>(8, 0xee), std::vector<uint8_t>(4, 0)
			};
			bool ran = run(*device, mb.finishKernelContainer(3), buffers, "narrow members in device memory");
			report(ran && buffers[1] == buffers[0], "8 and 16-bit members are copied from and to device memory");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
