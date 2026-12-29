// Builds AIR kernels in memory for the llvm.memcpy tests: the module, and the container (a metallib with one
// kernel) that Iridium and Indium read.
#pragma once

#include <llvm-c/BitWriter.h>
#include <llvm-c/Core.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

void append(std::vector<uint8_t>& out, const void* data, size_t size) {
	auto bytes = static_cast<const uint8_t*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

template<typename T>
void appendInteger(std::vector<uint8_t>& out, T value) {
	append(out, &value, sizeof(value));
}

void appendTag(std::vector<uint8_t>& out, const char* name, const std::vector<uint8_t>& payload) {
	append(out, name, 4);
	appendInteger<uint16_t>(out, static_cast<uint16_t>(payload.size()));
	append(out, payload.data(), payload.size());
}

std::vector<uint8_t> makeLibrary(const std::vector<uint8_t>& bitcode, const char* entryName, uint8_t stage = 2) {
	std::vector<uint8_t> list;
	appendInteger<uint32_t>(list, 1);
	std::vector<uint8_t> group, payload;
	payload.assign(entryName, entryName + std::strlen(entryName) + 1);
	appendTag(group, "NAME", payload);
	appendTag(group, "TYPE", { stage });
	payload.clear();
	appendInteger<uint64_t>(payload, bitcode.size());
	appendTag(group, "MDSZ", payload);
	appendTag(group, "OFFT", std::vector<uint8_t>(24, 0));
	append(group, "ENDT", 4);
	appendInteger<uint32_t>(list, static_cast<uint32_t>(group.size() + 4));
	append(list, group.data(), group.size());

	constexpr uint64_t headerSize = 88;
	uint64_t bitcodeOffset = headerSize + list.size();
	std::vector<uint8_t> library;
	append(library, "MTLB", 4);
	appendInteger<uint16_t>(library, 0x8001);
	appendInteger<uint16_t>(library, 1);
	appendInteger<uint16_t>(library, 2);
	appendInteger<uint8_t>(library, 0);
	appendInteger<uint8_t>(library, 0x81);
	appendInteger<uint16_t>(library, 10);
	appendInteger<uint16_t>(library, 15);
	for (uint64_t field: { bitcodeOffset + bitcode.size(), headerSize, uint64_t(list.size()), bitcodeOffset, uint64_t(0), bitcodeOffset, uint64_t(0), bitcodeOffset, uint64_t(bitcode.size()) }) {
		appendInteger<uint64_t>(library, field);
	}
	append(library, list.data(), list.size());
	append(library, bitcode.data(), bitcode.size());
	return library;
}

struct ModuleBuilder {
	LLVMContextRef c;
	LLVMModuleRef m;
	LLVMBuilderRef b;
	LLVMTypeRef i1, i8, i16, i32, i64, f32, v4f32, v2i32, ptrGlobal, ptrLocal, voidType, pairStruct, pairArray;
	LLVMValueRef kernel = nullptr;

	ModuleBuilder() {
		c = LLVMContextCreate();
		m = LLVMModuleCreateWithNameInContext("air-memcpy", c);
		b = LLVMCreateBuilderInContext(c);
		LLVMSetDataLayout(m, "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32");
		LLVMSetTarget(m, "air64-apple-macosx10.15.0");
		i1 = LLVMInt1TypeInContext(c);
		i8 = LLVMInt8TypeInContext(c);
		i16 = LLVMInt16TypeInContext(c);
		i32 = LLVMInt32TypeInContext(c);
		i64 = LLVMInt64TypeInContext(c);
		f32 = LLVMFloatTypeInContext(c);
		v4f32 = LLVMVectorType(f32, 4);
		v2i32 = LLVMVectorType(i32, 2);
		ptrGlobal = LLVMPointerType(i8, 1);
		ptrLocal = LLVMPointerType(i8, 0);
		voidType = LLVMVoidTypeInContext(c);
		LLVMTypeRef fields[] = { v4f32, v2i32 };
		pairStruct = LLVMStructTypeInContext(c, fields, 2, 0);
		pairArray = LLVMArrayType(pairStruct, 2);
	}

	~ModuleBuilder() {
		LLVMDisposeBuilder(b);
		LLVMDisposeModule(m);
		LLVMContextDispose(c);
	}

	LLVMMetadataRef str(const char* s) { return LLVMMDStringInContext2(c, s, std::strlen(s)); }
	LLVMMetadataRef number(int v) { return LLVMValueAsMetadata(LLVMConstInt(i32, v, 0)); }
	LLVMMetadataRef node(std::vector<LLVMMetadataRef> ops) { return LLVMMDNodeInContext2(c, ops.data(), ops.size()); }

	LLVMValueRef beginKernel(unsigned numBuffers = 1) {
		std::vector<LLVMTypeRef> params(numBuffers, ptrGlobal);
		kernel = LLVMAddFunction(m, "kernelMain", LLVMFunctionType(voidType, params.data(), numBuffers, 0));
		LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(c, kernel, "entry"));
		return kernel;
	}

	// An element of a new local array, the index of which is read from the first word of buffer `indexBuffer` (so the
	// array is not split into variables and the access to it stays a pointer to the element).
	LLVMValueRef dynamicSlot(LLVMTypeRef arrType, unsigned indexBuffer = 0) {
		auto alloca = LLVMBuildAlloca(b, arrType, "arr");
		auto dyn = LLVMBuildLoad2(b, i32, LLVMGetParam(kernel, indexBuffer), "dyn");
		LLVMValueRef idx[] = { LLVMConstInt(i32, 0, 0), dyn };
		return LLVMBuildGEP2(b, arrType, alloca, idx, 2, "slot");
	}

	LLVMValueRef declareMemcpy(const char* name, unsigned dstAS, unsigned srcAS) {
		LLVMTypeRef params[] = { LLVMPointerType(i8, dstAS), LLVMPointerType(i8, srcAS), i64, i1 };
		return LLVMAddFunction(m, name, LLVMFunctionType(voidType, params, 4, 0));
	}

	// `dstAlign` and `srcAlign` are the `align` attributes of the call's two pointers, 0 for none
	void emitMemcpyCall(LLVMValueRef fn, LLVMValueRef dst, LLVMValueRef src, uint64_t bytes, uint64_t dstAlign = 0, uint64_t srcAlign = 0, bool isVolatile = false) {
		LLVMValueRef args[] = { dst, src, LLVMConstInt(i64, bytes, 0), LLVMConstInt(i1, isVolatile ? 1 : 0, 0) };
		auto call = LLVMBuildCall2(b, LLVMGlobalGetValueType(fn), fn, args, 4, "");
		auto kind = LLVMGetEnumAttributeKindForName("align", 5);
		if (dstAlign) {
			LLVMAddCallSiteAttribute(call, 1, LLVMCreateEnumAttribute(c, kind, dstAlign));
		}
		if (srcAlign) {
			LLVMAddCallSiteAttribute(call, 2, LLVMCreateEnumAttribute(c, kind, srcAlign));
		}
	}

	LLVMValueRef byteOffset(LLVMValueRef pointer, uint64_t bytes) {
		LLVMValueRef index[] = { LLVMConstInt(i64, bytes, 0) };
		return LLVMBuildGEP2(b, i8, pointer, index, 1, "");
	}

	std::vector<uint8_t> finishKernelContainer(unsigned numBuffers = 1) {
		LLVMBuildRetVoid(b);
		std::vector<LLVMMetadataRef> args;
		for (unsigned i = 0; i < numBuffers; ++i) {
			std::string argName = "buf" + std::to_string(i);
			args.push_back(node({
				number(i), str("air.buffer"), str("air.location_index"), number(i), number(1),
				str("air.read_write"), str("air.address_space"), number(1),
				str("air.arg_type_size"), number(4), str("air.arg_type_align_size"), number(4),
				str("air.arg_type_name"), str("uint"), str("air.arg_name"), str(argName.c_str())
			}));
		}
		auto root = node({ LLVMValueAsMetadata(kernel), node({}), node(args) });
		LLVMAddNamedMetadataOperand(m, "air.kernel", LLVMMetadataAsValue(c, root));
		auto bc = LLVMWriteBitcodeToMemoryBuffer(m);
		auto start = reinterpret_cast<const uint8_t*>(LLVMGetBufferStart(bc));
		std::vector<uint8_t> bitcode(start, start + LLVMGetBufferSize(bc));
		LLVMDisposeMemoryBuffer(bc);
		return makeLibrary(bitcode, "kernelMain");
	}
};

} // namespace
