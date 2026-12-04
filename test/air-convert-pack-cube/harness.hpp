// Copyright (C) 2026 Lubos Dolezel
//
// Shared LLVM-C AIR builder and spirv-val helper for air-convert-pack-cube tests.
#pragma once

#include "module-builder.hpp"

#include <indium/indium.hpp>
#include <iridium/iridium.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace AirTest {

extern unsigned failures;

inline void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

inline bool validateSpirv(const char* spirvValPath, const void* data, size_t size) {
	if (!spirvValPath || !spirvValPath[0]) {
		return true;
	}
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

inline bool translateAndValidate(const char* spirvValPath, const std::vector<uint8_t>& container, Iridium::OutputInfo* outInfo = nullptr) {
	Iridium::OutputInfo localInfo;
	auto& info = outInfo ? *outInfo : localInfo;
	size_t spvSize = 0;
	void* spv = Iridium::translate(container.data(), container.size(), spvSize, info);
	if (!spv) {
		return false;
	}
	bool ok = validateSpirv(spirvValPath, spv, spvSize);
	std::free(spv);
	return ok;
}

struct KernelBuilder {
	LLVMContextRef c;
	LLVMModuleRef m;
	LLVMBuilderRef b;
	LLVMTypeRef i1, i8, i16, i32, i64, f16, f32, v2i1, v3i1, v2i32, v3i32, v2f16, v2f32, v4f32, v4f16, ptrGlobal, voidType;

	KernelBuilder() {
		c = LLVMContextCreate();
		m = LLVMModuleCreateWithNameInContext("air-convert-pack-cube", c);
		b = LLVMCreateBuilderInContext(c);
		LLVMSetDataLayout(m, "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f16:16:16-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32");
		LLVMSetTarget(m, "air64-apple-macosx10.15.0");
		i1 = LLVMInt1TypeInContext(c);
		i8 = LLVMInt8TypeInContext(c);
		i16 = LLVMInt16TypeInContext(c);
		i32 = LLVMInt32TypeInContext(c);
		i64 = LLVMInt64TypeInContext(c);
		f16 = LLVMHalfTypeInContext(c);
		f32 = LLVMFloatTypeInContext(c);
		v2i1 = LLVMVectorType(i1, 2);
		v3i1 = LLVMVectorType(i1, 3);
		v2i32 = LLVMVectorType(i32, 2);
		v3i32 = LLVMVectorType(i32, 3);
		v2f16 = LLVMVectorType(f16, 2);
		v2f32 = LLVMVectorType(f32, 2);
		v4f32 = LLVMVectorType(f32, 4);
		v4f16 = LLVMVectorType(f16, 4);
		ptrGlobal = LLVMPointerType(i8, 1);
		voidType = LLVMVoidTypeInContext(c);
	}

	~KernelBuilder() {
		LLVMDisposeBuilder(b);
		LLVMDisposeModule(m);
		LLVMContextDispose(c);
	}

	LLVMMetadataRef str(const char* s) { return LLVMMDStringInContext2(c, s, std::strlen(s)); }
	LLVMMetadataRef num(int v) { return LLVMValueAsMetadata(LLVMConstInt(i32, v, 0)); }
	LLVMMetadataRef node(std::vector<LLVMMetadataRef> ops) { return LLVMMDNodeInContext2(c, ops.data(), ops.size()); }

	LLVMMetadataRef bufferMeta(unsigned paramIdx, unsigned locIdx, const char* typeName, unsigned size, unsigned align, const char* argName) {
		return node({
			num(paramIdx), str("air.buffer"), str("air.location_index"), num(locIdx), num(1),
			str("air.read_write"), str("air.address_space"), num(1),
			str("air.arg_type_size"), num(size), str("air.arg_type_align_size"), num(align),
			str("air.arg_type_name"), str(typeName), str("air.arg_name"), str(argName),
		});
	}

	LLVMMetadataRef textureMeta(unsigned paramIdx, unsigned locIdx, const char* accessTag, const char* typeName, const char* argName) {
		return node({
			num(paramIdx), str("air.texture"), str("air.location_index"), num(locIdx), num(1),
			str(accessTag), str("air.arg_type_name"), str(typeName), str("air.arg_name"), str(argName),
		});
	}

	LLVMValueRef ptrAt(LLVMValueRef base, LLVMTypeRef elemType, unsigned index) {
		LLVMValueRef idx = LLVMConstInt(i32, index, 0);
		return LLVMBuildGEP2(b, elemType, base, &idx, 1, "");
	}

	std::vector<uint8_t> finish(LLVMValueRef kernel, std::vector<LLVMMetadataRef> args) {
		LLVMBuildRetVoid(b);
		auto root = node({ LLVMValueAsMetadata(kernel), node({}), node(args) });
		LLVMAddNamedMetadataOperand(m, "air.kernel", LLVMMetadataAsValue(c, root));
		auto bc = LLVMWriteBitcodeToMemoryBuffer(m);
		auto start = reinterpret_cast<const uint8_t*>(LLVMGetBufferStart(bc));
		std::vector<uint8_t> bitcode(start, start + LLVMGetBufferSize(bc));
		LLVMDisposeMemoryBuffer(bc);
		return makeLibrary(bitcode, "kernelMain");
	}
};

void runConvertAndPackTranslationTests(const char* spirvVal);
void runConvertAndPackGpuTests(Indium::Device& device, Indium::CommandQueue& queue);
void runCubeTranslationTests(const char* spirvVal);
void runCubeGpuTests(Indium::Device& device, Indium::CommandQueue& queue);

} // namespace AirTest
