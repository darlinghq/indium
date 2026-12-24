// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <llvm-c/BitWriter.h>

// Authors a function and writes the SPIR-V Iridium translates it to. Modes: "derivatives" is a fragment function
// that takes dfdx, dfdy and fwidth of a half, and "instance" is a vertex function whose [[instance_id]] parameter
// is a 16-bit integer.
int main(int argc, char** argv) try {
	if (argc != 3 || !Iridium::DynamicLLVM::init()) {
		return 2;
	}
	bool instance = std::strcmp(argv[1], "instance") == 0;
	if (!instance && std::strcmp(argv[1], "derivatives") != 0) {
		return 2;
	}
	auto c = LLVMContextCreate();
	auto m = LLVMModuleCreateWithNameInContext("authored-half-derivatives", c);
	auto f16 = LLVMHalfTypeInContext(c);
	auto f32 = LLVMFloatTypeInContext(c);
	auto i16 = LLVMInt16TypeInContext(c);
	auto i32 = LLVMInt32TypeInContext(c);
	auto v4 = LLVMVectorType(f32, 4);
	auto parameterType = instance ? i16 : LLVMVectorType(f32, 2);
	auto function = LLVMAddFunction(m, "authored", LLVMFunctionType(v4, &parameterType, 1, 0));
	auto writer = LLVMCreateBuilderInContext(c);
	LLVMPositionBuilderAtEnd(writer, LLVMAppendBasicBlockInContext(c, function, "entry"));
	auto n = [&](unsigned x) { return LLVMConstInt(i32, x, 0); };
	auto param = LLVMGetParam(function, 0);
	LLVMValueRef values[4];
	for (auto& value : values) {
		value = LLVMConstReal(f32, 1);
	}
	if (instance) {
		values[0] = LLVMBuildUIToFP(writer, param, f32, "x");
	} else {
		auto x = LLVMBuildFPTrunc(writer, LLVMBuildExtractElement(writer, param, n(0), "e"), f16, "half");
		auto derivativeType = LLVMFunctionType(f16, &f16, 1, 0);
		const char* names[] = { "air.dfdx.f16", "air.dfdy.f16", "air.fwidth.f16" };
		for (int i = 0; i < 3; i++) {
			auto derivative = LLVMAddFunction(m, names[i], derivativeType);
			values[i] = LLVMBuildFPExt(writer, LLVMBuildCall2(writer, derivativeType, derivative, &x, 1, "d"), f32, "f");
		}
	}
	auto color = LLVMGetUndef(v4);
	for (int i = 0; i < 4; i++) {
		color = LLVMBuildInsertElement(writer, color, values[i], n(i), "c");
	}
	LLVMBuildRet(writer, color);

	auto str = [&](const char* s) { return LLVMMDStringInContext(c, s, std::strlen(s)); };
	LLVMValueRef descriptor[] = { n(0), str(instance ? "air.instance_id" : "air.point_coord") };
	auto parameterNode = LLVMMDNodeInContext(c, descriptor, 2);
	LLVMValueRef position = str("air.position");
	LLVMValueRef positionNode = LLVMMDNodeInContext(c, &position, 1);
	LLVMValueRef root[] = { function, instance ? LLVMMDNodeInContext(c, &positionNode, 1) : LLVMMDNodeInContext(c, nullptr, 0),
		LLVMMDNodeInContext(c, &parameterNode, 1) };
	LLVMAddNamedMetadataOperand(m, instance ? "air.vertex" : "air.fragment", LLVMMDNodeInContext(c, root, 3));

	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(m);
	Iridium::AIR::Function translated(instance ? Iridium::AIR::Function::Type::Vertex : Iridium::AIR::Function::Type::Fragment,
		"authored", LLVMGetBufferStart(bitcode), LLVMGetBufferSize(bitcode));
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
	FILE* f = std::fopen(argv[2], "wb");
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
