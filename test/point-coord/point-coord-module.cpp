// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <llvm-c/BitWriter.h>

// Authors a fragment function whose only parameter carries the air.point_coord kind (MSL [[point_coord]]), and
// writes the SPIR-V Iridium translates it to. Modes: "float2" (the form the Metal Shading Language gives it),
// "float3" and "scalar" (not a float2: the translation must be refused).
int main(int argc, char** argv) try {
	if (argc != 3 || !Iridium::DynamicLLVM::init()) {
		return 2;
	}
	bool float3 = std::strcmp(argv[1], "float3") == 0;
	bool scalar = std::strcmp(argv[1], "scalar") == 0;
	if (!float3 && !scalar && std::strcmp(argv[1], "float2") != 0) {
		return 2;
	}
	auto c = LLVMContextCreate();
	auto m = LLVMModuleCreateWithNameInContext("authored-point-coord", c);
	auto f32 = LLVMFloatTypeInContext(c);
	auto i32 = LLVMInt32TypeInContext(c);
	auto v4 = LLVMVectorType(f32, 4);
	auto parameterType = scalar ? f32 : LLVMVectorType(f32, float3 ? 3 : 2);
	auto ft = LLVMFunctionType(v4, &parameterType, 1, 0);
	auto function = LLVMAddFunction(m, "authoredFragment", ft);
	auto writer = LLVMCreateBuilderInContext(c);
	LLVMPositionBuilderAtEnd(writer, LLVMAppendBasicBlockInContext(c, function, "entry"));
	// the color is made from the point coordinate: (x, y, 0, 1)
	auto param = LLVMGetParam(function, 0);
	auto zero = LLVMConstReal(f32, 0);
	auto one = LLVMConstReal(f32, 1);
	auto n = [&](unsigned x) { return LLVMConstInt(i32, x, 0); };
	LLVMValueRef x = scalar ? param : LLVMBuildExtractElement(writer, param, n(0), "x");
	LLVMValueRef y = scalar ? param : LLVMBuildExtractElement(writer, param, n(1), "y");
	auto color = LLVMGetUndef(v4);
	color = LLVMBuildInsertElement(writer, color, x, n(0), "c0");
	color = LLVMBuildInsertElement(writer, color, y, n(1), "c1");
	color = LLVMBuildInsertElement(writer, color, zero, n(2), "c2");
	color = LLVMBuildInsertElement(writer, color, one, n(3), "c3");
	LLVMBuildRet(writer, color);

	auto str = [&](const char* s) { return LLVMMDStringInContext(c, s, std::strlen(s)); };
	LLVMValueRef descriptor[] = { n(0), str("air.point_coord") };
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
