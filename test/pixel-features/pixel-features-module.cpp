// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <llvm-c/BitWriter.h>

int main(int argc, char** argv) try {
	if (argc != 3 || !Iridium::DynamicLLVM::init()) return 2;
	const bool ordered = std::strcmp(argv[1], "ordered") == 0;
	const bool bary2 = std::strcmp(argv[1], "bary2") == 0;
	const bool noPerspective = std::strcmp(argv[1], "bary-no-perspective") == 0;
	if (!ordered && !bary2 && !noPerspective && std::strcmp(argv[1], "bary3") != 0) return 2;

	auto c = LLVMContextCreate();
	auto m = LLVMModuleCreateWithNameInContext("authored-pixel-features", c);
	auto f32 = LLVMFloatTypeInContext(c);
	auto i8 = LLVMInt8TypeInContext(c);
	auto i32 = LLVMInt32TypeInContext(c);
	auto v4 = LLVMVectorType(f32, 4);
	LLVMTypeRef parameterType = ordered ? LLVMPointerType(i8, 1) : LLVMVectorType(f32, bary2 ? 2 : 3);
	auto returnType = ordered ? LLVMVoidTypeInContext(c) : v4;
	auto function = LLVMAddFunction(m, "authoredFragment", LLVMFunctionType(returnType, &parameterType, 1, 0));
	auto writer = LLVMCreateBuilderInContext(c);
	LLVMPositionBuilderAtEnd(writer, LLVMAppendBasicBlockInContext(c, function, "entry"));
	if (ordered) {
		LLVMBuildRetVoid(writer);
	} else {
		auto param = LLVMGetParam(function, 0);
		auto n = [&](unsigned x) { return LLVMConstInt(i32, x, 0); };
		auto color = LLVMGetUndef(v4);
		for (unsigned lane = 0; lane < (bary2 ? 2u : 3u); ++lane) {
			color = LLVMBuildInsertElement(writer, color, LLVMBuildExtractElement(writer, param, n(lane), ""), n(lane), "");
		}
		color = LLVMBuildInsertElement(writer, color, LLVMConstReal(f32, 1), n(3), "");
		LLVMBuildRet(writer, color);
	}

	auto str = [&](const char* s) { return LLVMMDStringInContext2(c, s, std::strlen(s)); };
	auto number = [&](unsigned value) { return LLVMValueAsMetadata(LLVMConstInt(i32, value, 0)); };
	auto node = [&](std::vector<LLVMMetadataRef> operands) {
		return LLVMMDNodeInContext2(c, operands.data(), operands.size());
	};
	LLVMMetadataRef descriptor;
	if (ordered) {
		descriptor = node({ number(0), str("air.buffer"), str("air.location_index"), number(0), number(1),
			str("air.read_write"), str("air.address_space"), number(1), str("air.raster_order_group"), number(0),
			str("air.arg_type_size"), number(4), str("air.arg_type_align_size"), number(4),
			str("air.arg_type_name"), str("uint"), str("air.arg_name"), str("values") });
	} else {
		descriptor = node({ number(0), str("air.barycentric_coord"), str("air.center"),
			str(noPerspective ? "air.no_perspective" : "air.perspective"), str("air.arg_type_name"),
			str(bary2 ? "float2" : "float3"), str("air.arg_name"), str("b") });
	}
	auto root = node({ LLVMValueAsMetadata(function), node({}), node({ descriptor }) });
	LLVMAddNamedMetadataOperand(m, "air.fragment", LLVMMetadataAsValue(c, root));
	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(m);
	Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Fragment, "authoredFragment",
		LLVMGetBufferStart(bitcode), LLVMGetBufferSize(bitcode));
	Iridium::SPIRV::Builder builder;
	builder.setVersion(1, 5);
	builder.requireCapability(Iridium::SPIRV::Capability::Shader);
	builder.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
	builder.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
	builder.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
	Iridium::OutputInfo info;
	translated.analyze(builder, info);
	size_t size = 0;
	void* bytes = builder.finalize(size);
	FILE* output = std::fopen(argv[2], "wb");
	if (!output) return 3;
	std::fwrite(bytes, 1, size, output);
	std::fclose(output);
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
