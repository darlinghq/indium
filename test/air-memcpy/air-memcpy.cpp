// llvm.memcpy of a constant length in AIR kernels, translated by Iridium and checked with spirv-val: the copies
// between device memory (physical pointers) and a kernel's own memory, the alignment the accesses to device memory
// declare (the `align` attributes of the call, and the offset of the leaf), and what is refused. The same kernels
// run on a device in test/air-memcpy-run.

#include "../../src/iridium/air.cpp"
#include "module-builder.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

// Calls `visit(opcode, words, count)` for every instruction of a SPIR-V module.
template<typename Visit>
void forEachInstruction(const void* data, size_t size, Visit&& visit) {
	if (!data || size < 20 || (size % 4) != 0) {
		return;
	}
	const size_t wordCount = size / 4;
	std::vector<uint32_t> words(wordCount);
	std::memcpy(words.data(), data, size);
	for (size_t at = 5; at < wordCount;) {
		uint32_t count = words[at] >> 16;
		if (count == 0 || at + count > wordCount) {
			break;
		}
		visit(static_cast<uint16_t>(words[at] & 0xffff), &words[at], count);
		at += count;
	}
}

size_t countSpirvOpcode(const void* data, size_t size, uint16_t targetOpcode) {
	size_t hits = 0;
	forEachInstruction(data, size, [&](uint16_t opcode, const uint32_t*, uint32_t) {
		hits += opcode == targetOpcode;
	});
	return hits;
}

// The Aligned operands of the OpLoad (opcode 61) or OpStore (62) instructions that have one, in order.
std::vector<uint32_t> alignedAccesses(const void* data, size_t size, uint16_t accessOpcode) {
	std::vector<uint32_t> alignments;
	forEachInstruction(data, size, [&](uint16_t opcode, const uint32_t* words, uint32_t count) {
		if (opcode != accessOpcode) {
			return;
		}
		// OpLoad: type, result, pointer, memory access; OpStore: pointer, object, memory access. The Aligned
		// literal comes after the access mask (Volatile, the bit before it, has no operand).
		const uint32_t maskAt = accessOpcode == 61 ? 4 : 3;
		if (count > maskAt + 1 && (words[maskAt] & 2)) {
			alignments.push_back(words[maskAt + 1]);
		}
	});
	return alignments;
}

// Runs spirv-val on the module, which it reads from its standard input.
bool validateSpirv(const char* spirvValPath, const void* data, size_t size) {
	int input[2];
	if (pipe(input) != 0) {
		return false;
	}
	pid_t pid = fork();
	if (pid == 0) {
		dup2(input[0], 0);
		close(input[0]);
		close(input[1]);
		execlp(spirvValPath, spirvValPath, "--target-env", "vulkan1.3", "-", nullptr);
		_exit(127);
	}
	close(input[0]);
	bool written = pid > 0;
	for (size_t done = 0; written && done < size;) {
		auto n = write(input[1], static_cast<const char*>(data) + done, size - done);
		if (n <= 0) {
			written = false;
		} else {
			done += static_cast<size_t>(n);
		}
	}
	close(input[1]);
	int status = 0;
	return written && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

struct TestCase {
	const char* name;
	std::function<std::vector<uint8_t>()> makeContainer;
	bool expectSuccess;
	const char* expectedError;
	size_t minConvertUToPtrCount;
	// The Aligned operands of the loads and the stores of the module, in order, for the cases that check them. The
	// first load of a kernel that has a local array is the one that reads the array's index, which keeps the array
	// from being split into variables (and the copy into its elements from being done by the optimizer).
	std::vector<uint32_t> alignedLoads;
	std::vector<uint32_t> alignedStores;
	bool checkAlignment = false;
};

} // namespace

int main(int argc, char** argv) {
	if (!Iridium::DynamicLLVM::init()) {
		return 2;
	}
	const char* spirvValPath = argc > 1 ? argv[1] : "spirv-val";

	std::vector<TestCase> cases = {
		{
			"psb-to-psb-32bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p1.i64", 1, 1);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), LLVMGetParam(k, 1), 32, 8, 16);
				return mb.finishKernelContainer(2);
			},
			// a word access declares the alignment of a word, whatever the pointers promise beyond it
			true, nullptr, 14, std::vector<uint32_t>(8, 4), std::vector<uint32_t>(8, 4), true
		},
		{
			"psb-to-psb-pointer-aligned-to-2-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p1.i64", 1, 1);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), LLVMGetParam(k, 1), 32, 16, 2);
				return mb.finishKernelContainer(2);
			},
			false, "requires 4-byte aligned pointers", 0
		},
		{
			"psb-to-psb-32bytes-without-align-attributes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p1.i64", 1, 1);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), LLVMGetParam(k, 1), 32);
				return mb.finishKernelContainer(2);
			},
			// a pointer with no align attribute is taken to be aligned as the copy needs
			true, nullptr, 14, std::vector<uint32_t>(8, 4), std::vector<uint32_t>(8, 4), true
		},
		{
			"psb-to-function-24bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 24);
				LLVMValueRef idxField[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairStruct, slot, idxField, 2, ""), "vec");
				LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 1
		},
		{
			"function-to-psb-24bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				LLVMValueRef idxVec[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				LLVMValueRef idxInt[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v4f32), LLVMBuildGEP2(mb.b, mb.pairStruct, slot, idxVec, 2, ""));
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v2i32), LLVMBuildGEP2(mb.b, mb.pairStruct, slot, idxInt, 2, ""));
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p0.i64", 1, 0);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), slot, 24);
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 1
		},
		{
			"psb-to-function-array-64bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto alloca = LLVMBuildAlloca(mb.b, mb.pairArray, "arr");
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, alloca, LLVMGetParam(k, 0), 32);
				mb.emitMemcpyCall(fn, alloca, LLVMGetParam(k, 0), 64);
				auto dyn = LLVMBuildLoad2(mb.b, mb.i32, LLVMGetParam(k, 0), "dyn");
				LLVMValueRef idx[] = { LLVMConstInt(mb.i32, 0, 0), dyn, LLVMConstInt(mb.i32, 0, 0) };
				auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairArray, alloca, idx, 3, ""), "vec");
				LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 4
		},
		{
			"function-to-function-24bytes-and-32bytes",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto srcSlot = mb.dynamicSlot(mb.pairArray);
				auto dstSlot = mb.dynamicSlot(mb.pairArray);
				LLVMValueRef idxVec[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				LLVMValueRef idxInt[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v4f32), LLVMBuildGEP2(mb.b, mb.pairStruct, srcSlot, idxVec, 2, ""));
				LLVMBuildStore(mb.b, LLVMConstNull(mb.v2i32), LLVMBuildGEP2(mb.b, mb.pairStruct, srcSlot, idxInt, 2, ""));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p0.i64", 0, 0);
				mb.emitMemcpyCall(fn, dstSlot, srcSlot, 24);
				mb.emitMemcpyCall(fn, srcSlot, dstSlot, 32);
				auto vec = LLVMBuildLoad2(mb.b, mb.v4f32, LLVMBuildGEP2(mb.b, mb.pairStruct, srcSlot, idxVec, 2, ""), "vec");
				LLVMBuildStore(mb.b, vec, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 0
		},
		{
			"psb-to-psb-unaligned-6bytes-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p1.i64", 1, 1);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), LLVMGetParam(k, 1), 6);
				return mb.finishKernelContainer(2);
			},
			false, "4-byte multiple", 0
		},
		{
			"psb-to-function-oob-128bytes-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 128);
				return mb.finishKernelContainer(1);
			},
			false, "llvm.memcpy copies more than a local or constant array holds", 0
		},
		{
			// Vulkan does not take an access of an i64 that is declared less than 8-aligned
			"psb-to-function-packed-i64-at-offset-4-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				LLVMTypeRef packedFields[] = { mb.i32, mb.i64 };
				auto packed = LLVMStructTypeInContext(mb.c, packedFields, 2, 1);
				auto local = mb.dynamicSlot(LLVMArrayType(packed, 2));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, local, LLVMGetParam(k, 0), 12, 4, 8);
				return mb.finishKernelContainer(1);
			},
			false, "aligned to less than a physical leaf needs", 0
		},
		{
			// the source is the buffer at byte 4: an i64 copied from it is not 8-aligned, however the local is
			"psb-to-function-i64-from-byte-4-of-the-buffer-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto local = mb.dynamicSlot(LLVMArrayType(mb.i64, 2));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, local, mb.byteOffset(LLVMGetParam(k, 0), 4), 8, 8, 4);
				LLVMBuildStore(mb.b, LLVMBuildLoad2(mb.b, mb.i64, local, "wide"), LLVMGetParam(k, 1));
				return mb.finishKernelContainer(2);
			},
			false, "aligned to less than a physical leaf needs", 0
		},
		{
			// the same bytes as two 32-bit integers need 4-byte alignment only, which the pointer promises
			"psb-to-function-two-words-from-byte-4-of-the-buffer",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto local = mb.dynamicSlot(LLVMArrayType(mb.v2i32, 2));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, local, mb.byteOffset(LLVMGetParam(k, 0), 4), 8, 8, 4);
				LLVMBuildStore(mb.b, LLVMBuildLoad2(mb.b, mb.v2i32, local, "words"), LLVMGetParam(k, 1));
				return mb.finishKernelContainer(2);
			},
			true, nullptr, 1, { 4, 4 }, { 8 }, true
		},
		{
			// 8 bytes at offset 8 of a 16-aligned pointer are 8-aligned
			"psb-to-function-i64-at-offset-8-of-a-16-aligned-pointer",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				LLVMTypeRef fields[] = { mb.i64, mb.i64 };
				auto pair = LLVMStructTypeInContext(mb.c, fields, 2, 0);
				auto local = mb.dynamicSlot(LLVMArrayType(pair, 2));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, local, LLVMGetParam(k, 0), 16, 16, 16);
				LLVMValueRef idx[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 1, 0) };
				LLVMBuildStore(mb.b, LLVMBuildLoad2(mb.b, mb.i64, LLVMBuildGEP2(mb.b, pair, local, idx, 2, ""), "second"), LLVMGetParam(k, 1));
				return mb.finishKernelContainer(2);
			},
			true, nullptr, 1, { 4, 8, 8 }, { 8 }, true
		},
		{
			// the same copy with a pointer that is 8-aligned: the access is
			"psb-to-function-i64-from-8-aligned-pointer",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto local = mb.dynamicSlot(LLVMArrayType(mb.i64, 2));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, local, LLVMGetParam(k, 0), 8, 8, 8);
				LLVMBuildStore(mb.b, LLVMBuildLoad2(mb.b, mb.i64, local, "wide"), LLVMGetParam(k, 1));
				return mb.finishKernelContainer(2);
			},
			true, nullptr, 0, { 4, 8 }, { 8 }, true
		},
		{
			// a volatile copy is translated like any other; see the comment of emitMemcpy
			"psb-to-function-volatile-copy",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(2);
				auto local = mb.dynamicSlot(LLVMArrayType(mb.i32, 2));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, local, LLVMGetParam(k, 0), 4, 4, 4, true);
				LLVMBuildStore(mb.b, LLVMBuildLoad2(mb.b, mb.i32, local, "word"), LLVMGetParam(k, 1));
				return mb.finishKernelContainer(2);
			},
			true, nullptr, 0, { 4, 4 }, { 4 }, true
		},
		{
			// function memory needs no 8 and 16-bit storage features, so such leaves are copied there
			"function-to-function-narrow-members",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				LLVMTypeRef fields[] = { mb.i16, mb.i16, mb.i8, mb.i8, mb.i16 };
				auto type = LLVMStructTypeInContext(mb.c, fields, 5, 0);
				auto src = mb.dynamicSlot(LLVMArrayType(type, 2));
				auto dst = mb.dynamicSlot(LLVMArrayType(type, 2));
				LLVMValueRef idx0[] = { LLVMConstInt(mb.i32, 0, 0), LLVMConstInt(mb.i32, 0, 0) };
				LLVMBuildStore(mb.b, LLVMConstInt(mb.i16, 0x1234, 0), LLVMBuildGEP2(mb.b, type, src, idx0, 2, ""));
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p0.i64", 0, 0);
				// the first four members, 6 bytes: a copy of less than the whole structure goes member by member
				mb.emitMemcpyCall(fn, dst, src, 6);
				auto wide = LLVMBuildZExt(mb.b, LLVMBuildLoad2(mb.b, mb.i16, LLVMBuildGEP2(mb.b, type, dst, idx0, 2, ""), "narrow"), mb.i32, "wide");
				LLVMBuildStore(mb.b, wide, LLVMGetParam(k, 0));
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 0
		},
		{
			// 8 and 16-bit leaves in device memory are loaded and stored as themselves, as a plain narrow load or store is
			"psb-to-function-narrow-members",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				LLVMTypeRef fields[] = { mb.i16, mb.i16, mb.i8, mb.i8, mb.i16 };
				auto shortArr = LLVMArrayType(LLVMStructTypeInContext(mb.c, fields, 5, 0), 2);
				auto slot = mb.dynamicSlot(shortArr);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 8);
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 0
		},
		{
			// a 16-bit leaf at byte 2 of a pointer that promises 4 is 2-aligned
			"function-to-psb-narrow-members-alignment",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				LLVMTypeRef fields[] = { mb.i16, mb.i16 };
				auto shortArr = LLVMArrayType(LLVMStructTypeInContext(mb.c, fields, 2, 0), 2);
				auto slot = mb.dynamicSlot(shortArr);
				auto fn = mb.declareMemcpy("llvm.memcpy.p1.p0.i64", 1, 0);
				mb.emitMemcpyCall(fn, LLVMGetParam(k, 0), slot, 4, 4, 4);
				return mb.finishKernelContainer(1);
			},
			true, nullptr, 0, { 4 }, { 2, 2 }, true
		},
		{
			"psb-to-function-partial-leaf-20bytes-rejected",
			[]() {
				ModuleBuilder mb;
				auto k = mb.beginKernel(1);
				auto slot = mb.dynamicSlot(mb.pairArray);
				auto fn = mb.declareMemcpy("llvm.memcpy.p0.p1.i64", 0, 1);
				mb.emitMemcpyCall(fn, slot, LLVMGetParam(k, 0), 20);
				return mb.finishKernelContainer(1);
			},
			false, "partial leaf", 0
		},
	};

	unsigned failures = 0;
	for (const auto& tc: cases) {
		auto container = tc.makeContainer();
		std::string err;
		void* spv = nullptr;
		size_t spvSize = 0;
		try {
			Iridium::AIR::Library lib(container.data(), container.size());
			Iridium::SPIRV::Builder builder;
			Iridium::OutputInfo outInfo;
			lib.buildModule(builder, outInfo);
			spv = builder.finalize(spvSize);
		} catch (const std::exception& e) {
			err = e.what();
		}

		bool ok = false;
		if (tc.expectSuccess) {
			const size_t ptrCasts = countSpirvOpcode(spv, spvSize, 120);
			ok = err.empty() && spv && ptrCasts >= tc.minConvertUToPtrCount && validateSpirv(spirvValPath, spv, spvSize);
			if (ok && tc.checkAlignment) {
				auto loads = alignedAccesses(spv, spvSize, 61);
				auto stores = alignedAccesses(spv, spvSize, 62);
				ok = loads == tc.alignedLoads && stores == tc.alignedStores;
				if (!ok) {
					err = "aligned loads:";
					for (auto value: loads) {
						err += " " + std::to_string(value);
					}
					err += "; stores:";
					for (auto value: stores) {
						err += " " + std::to_string(value);
					}
				}
			}
		} else {
			ok = !err.empty() && err.find(tc.expectedError) != std::string::npos;
		}
		std::free(spv);
		std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", tc.name, err.empty() ? "" : ": ", err.c_str());
		failures += !ok;
	}

	return failures ? 1 : 0;
}
