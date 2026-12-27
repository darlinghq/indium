// Copyright (C) 2026 Lubos Dolezel
//
// An AIR output kind the translator does not know must be refused rather than assigned a user Location.

#include "../../src/iridium/air.cpp"

#include <llvm-c/BitWriter.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

LLVMMetadataRef text(LLVMContextRef context, const char* value) {
	return LLVMMDStringInContext2(context, value, std::strlen(value));
}

LLVMMetadataRef node(LLVMContextRef context, std::vector<LLVMMetadataRef> operands) {
	return LLVMMDNodeInContext2(context, operands.data(), operands.size());
}

}

int main() {
	if (!Iridium::DynamicLLVM::init()) return 2;
	auto context = LLVMContextCreate();
	auto module = LLVMModuleCreateWithNameInContext("unknown-stage-output", context);
	auto resultType = LLVMStructCreateNamed(context, "Result");
	auto floatType = LLVMFloatTypeInContext(context);
	LLVMStructSetBody(resultType, &floatType, 1, false);
	auto function = LLVMAddFunction(module, "unknownOutput", LLVMFunctionType(resultType, nullptr, 0, false));
	auto builder = LLVMCreateBuilderInContext(context);
	LLVMPositionBuilderAtEnd(builder, LLVMAppendBasicBlockInContext(context, function, "entry"));
	auto result = LLVMBuildInsertValue(builder, LLVMGetUndef(resultType), LLVMConstReal(floatType, 1), 0, "result");
	LLVMBuildRet(builder, result);
	auto descriptor = node(context, { text(context, "air.future_stage_output"),
		text(context, "air.arg_type_name"), text(context, "float") });
	auto root = node(context, { LLVMValueAsMetadata(function), node(context, { descriptor }), node(context, {}) });
	LLVMAddNamedMetadataOperand(module, "air.fragment", LLVMMetadataAsValue(context, root));
	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(module);

	std::string message;
	try {
		Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Fragment, "unknownOutput",
			LLVMGetBufferStart(bitcode), LLVMGetBufferSize(bitcode));
		Iridium::SPIRV::Builder spirv;
		spirv.setVersion(1, 5);
		spirv.requireCapability(Iridium::SPIRV::Capability::Shader);
		spirv.setAddressingModel(Iridium::SPIRV::AddressingModel::Logical);
		spirv.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
		Iridium::OutputInfo info;
		translated.analyze(spirv, info);
	} catch (const std::exception& exception) {
		message = exception.what();
	}

	LLVMDisposeMemoryBuffer(bitcode);
	LLVMDisposeBuilder(builder);
	LLVMDisposeModule(module);
	LLVMContextDispose(context);
	bool ok = message.find("air.future_stage_output") != std::string::npos
		&& message.find("not supported") != std::string::npos;
	std::printf("%s unknown special output: %s\n", ok ? "PASS" : "FAIL",
		message.empty() ? "translated" : message.c_str());
	return ok ? 0 : 1;
}
