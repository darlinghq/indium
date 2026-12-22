// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <llvm-c/BitWriter.h>

// Authors a fragment function that calls MSL's floating-point fmin3, fmax3 and fmedian3 (air.fmin3, air.fast_fmax3,
// air.fmedian3 and the others) on scalar and vector floats, and writes the SPIR-V Iridium translates it to. The
// operands are made from the fragment position, so nothing is folded.
int main(int argc, char** argv) try {
	if (argc != 2 || !Iridium::DynamicLLVM::init()) {
		return 2;
	}
	auto c = LLVMContextCreate();
	auto m = LLVMModuleCreateWithNameInContext("authored-float-min-max3", c);
	auto f32 = LLVMFloatTypeInContext(c);
	auto i32 = LLVMInt32TypeInContext(c);
	auto v4 = LLVMVectorType(f32, 4);
	auto ft = LLVMFunctionType(v4, &v4, 1, 0);
	auto function = LLVMAddFunction(m, "authoredFragment", ft);
	auto writer = LLVMCreateBuilderInContext(c);
	LLVMPositionBuilderAtEnd(writer, LLVMAppendBasicBlockInContext(c, function, "entry"));
	auto position = LLVMGetParam(function, 0);
	auto n = [&](unsigned x) { return LLVMConstInt(i32, x, 0); };
	auto splat = [&](double value) {
		LLVMValueRef lanes[] = { LLVMConstReal(f32, value), LLVMConstReal(f32, value), LLVMConstReal(f32, value), LLVMConstReal(f32, value) };
		return LLVMConstVector(lanes, 4);
	};
	auto call = [&](const char* name, LLVMTypeRef type, LLVMValueRef a, LLVMValueRef b, LLVMValueRef d) {
		LLVMTypeRef types[] = { type, type, type };
		auto functionType = LLVMFunctionType(type, types, 3, 0);
		auto callee = LLVMAddFunction(m, name, functionType);
		LLVMValueRef arguments[] = { a, b, d };
		return LLVMBuildCall2(writer, functionType, callee, arguments, 3, "r");
	};
	auto scaled = LLVMBuildFMul(writer, position, splat(2), "scaled");
	auto shifted = LLVMBuildFAdd(writer, position, splat(1), "shifted");
	auto x = LLVMBuildExtractElement(writer, position, n(0), "x");
	auto y = LLVMBuildExtractElement(writer, position, n(1), "y");
	auto z = LLVMBuildExtractElement(writer, position, n(2), "z");
	auto fastMax = call("air.fast_fmax3.f32", f32, x, y, z);
	auto min = call("air.fmin3.f32", f32, x, y, z);
	auto median = call("air.fmedian3.f32", f32, x, y, z);
	auto vectorMax = call("air.fmax3.v4f32", v4, position, scaled, shifted);
	auto vectorMin = call("air.fast_fmin3.v4f32", v4, position, scaled, shifted);
	auto vectorMedian = call("air.fmedian3.v4f32", v4, position, scaled, shifted);
	// every result reaches the output
	auto sum = LLVMBuildFAdd(writer, LLVMBuildFAdd(writer, vectorMax, vectorMin, "s0"), vectorMedian, "s1");
	auto scalars = LLVMBuildFAdd(writer, LLVMBuildFAdd(writer, fastMax, min, "s2"), median, "s3");
	auto color = LLVMBuildInsertElement(writer, sum, scalars, n(3), "color");
	LLVMBuildRet(writer, color);

	auto str = [&](const char* s) { return LLVMMDStringInContext(c, s, std::strlen(s)); };
	LLVMValueRef descriptor[] = { n(0), str("air.position") };
	auto parameterNode = LLVMMDNodeInContext(c, descriptor, 2);
	LLVMValueRef root[] = { function, LLVMMDNodeInContext(c, nullptr, 0), LLVMMDNodeInContext(c, &parameterNode, 1) };
	LLVMAddNamedMetadataOperand(m, "air.fragment", LLVMMDNodeInContext(c, root, 3));

	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(m);
	Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Fragment, "authoredFragment", LLVMGetBufferStart(bitcode),
		LLVMGetBufferSize(bitcode));
	Iridium::SPIRV::Builder b;
	b.setVersion(1, 5);
	b.requireCapability(Iridium::SPIRV::Capability::Shader);
	b.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
	b.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
	b.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
	Iridium::OutputInfo info;
	translated.analyze(b, info);
	size_t size;
	void* bytes = b.finalize(size);
	FILE* f = std::fopen(argv[1], "wb");
	if (!f) {
		return 3;
	}
	std::fwrite(bytes, 1, size, f);
	std::fclose(f);
	std::free(bytes);
	LLVMDisposeMemoryBuffer(bitcode);
	LLVMDisposeBuilder(writer);
	LLVMDisposeModule(m);
	LLVMContextDispose(c);
	return 0;
} catch (const std::exception& e) {
	std::fprintf(stderr, "%s\n", e.what());
	return 1;
}
