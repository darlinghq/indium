// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <llvm-c/BitWriter.h>

// Authors a fragment function whose arithmetic the compiler that made it contracted into LLVM's fused multiply-add
// intrinsics, llvm.fmuladd and llvm.fma, on a scalar and a vector float, and writes the SPIR-V Iridium translates it
// to. The operands come from the fragment position, so nothing is folded.
int main(int argc, char** argv) try {
	if (argc != 2 || !Iridium::DynamicLLVM::init()) {
		return 2;
	}
	auto context = LLVMContextCreate();
	auto module = LLVMModuleCreateWithNameInContext("authored-fused-multiply-add", context);
	auto f32 = LLVMFloatTypeInContext(context);
	auto i32 = LLVMInt32TypeInContext(context);
	auto v4 = LLVMVectorType(f32, 4);
	auto fragmentType = LLVMFunctionType(v4, &v4, 1, 0);
	auto fragment = LLVMAddFunction(module, "authoredFragment", fragmentType);
	auto writer = LLVMCreateBuilderInContext(context);
	LLVMPositionBuilderAtEnd(writer, LLVMAppendBasicBlockInContext(context, fragment, "entry"));
	auto position = LLVMGetParam(fragment, 0);
	auto index = [&](unsigned value) { return LLVMConstInt(i32, value, 0); };
	auto intrinsic = [&](const char* name, LLVMTypeRef type, LLVMValueRef a, LLVMValueRef b, LLVMValueRef c) {
		LLVMTypeRef parameters[] = { type, type, type };
		auto type3 = LLVMFunctionType(type, parameters, 3, 0);
		LLVMValueRef callee = LLVMGetNamedFunction(module, name);
		if (!callee) {
			callee = LLVMAddFunction(module, name, type3);
		}
		LLVMValueRef arguments[] = { a, b, c };
		return LLVMBuildCall2(writer, type3, callee, arguments, 3, "fused");
	};
	auto x = LLVMBuildExtractElement(writer, position, index(0), "x");
	auto y = LLVMBuildExtractElement(writer, position, index(1), "y");
	auto z = LLVMBuildExtractElement(writer, position, index(2), "z");
	LLVMValueRef reversed[] = { index(3), index(2), index(1), index(0) };
	auto swizzled = LLVMBuildShuffleVector(writer, position, LLVMGetUndef(v4), LLVMConstVector(reversed, 4), "swizzled");
	auto scalarMulAdd = intrinsic("llvm.fmuladd.f32", f32, x, y, z);
	auto scalarFma = intrinsic("llvm.fma.f32", f32, y, z, scalarMulAdd);
	auto vectorMulAdd = intrinsic("llvm.fmuladd.v4f32", v4, position, swizzled, position);
	auto vectorFma = intrinsic("llvm.fma.v4f32", v4, swizzled, vectorMulAdd, swizzled);
	auto color = LLVMBuildInsertElement(writer, vectorFma, scalarFma, index(3), "color");
	LLVMBuildRet(writer, color);

	auto text = [&](const char* value) { return LLVMMDStringInContext(context, value, std::strlen(value)); };
	LLVMValueRef parameter[] = { index(0), text("air.position") };
	auto parameterNode = LLVMMDNodeInContext(context, parameter, 2);
	LLVMValueRef entry[] = { fragment, LLVMMDNodeInContext(context, nullptr, 0), LLVMMDNodeInContext(context, &parameterNode, 1) };
	LLVMAddNamedMetadataOperand(module, "air.fragment", LLVMMDNodeInContext(context, entry, 3));

	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(module);
	Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Fragment, "authoredFragment", LLVMGetBufferStart(bitcode),
		LLVMGetBufferSize(bitcode));
	Iridium::SPIRV::Builder builder;
	builder.setVersion(1, 5);
	builder.requireCapability(Iridium::SPIRV::Capability::Shader);
	builder.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
	builder.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
	builder.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
	Iridium::OutputInfo info;
	translated.analyze(builder, info);
	size_t size;
	void* words = builder.finalize(size);
	FILE* output = std::fopen(argv[1], "wb");
	if (!output) {
		return 3;
	}
	std::fwrite(words, 1, size, output);
	std::fclose(output);
	std::free(words);
	LLVMDisposeMemoryBuffer(bitcode);
	LLVMDisposeBuilder(writer);
	LLVMDisposeModule(module);
	LLVMContextDispose(context);
	return 0;
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
