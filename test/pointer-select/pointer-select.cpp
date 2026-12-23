// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <llvm-c/BitWriter.h>

// Authors a kernel that picks one of two addresses with a select and reads through the one it picked, and writes the
// SPIR-V Iridium translates it to. Shapes:
// - buffers: out[id] = (id & 1 ? a : b)[id], the two addresses being buffer arguments;
// - loaded: the same with the first address loaded from buffer argument a;
// - texture: one operand is a texture argument, which is no address; translation must refuse it.
int main(int argc, char** argv) try {
	if (argc != 3 || !Iridium::DynamicLLVM::init()) {
		return 2;
	}
	std::string shape = argv[1];
	if (shape != "buffers" && shape != "loaded" && shape != "texture") {
		return 3;
	}
	auto context = LLVMContextCreate();
	auto module = LLVMModuleCreateWithNameInContext("authored-pointer-select", context);
	auto device = LLVMPointerTypeInContext(context, 1);
	auto i32 = LLVMInt32TypeInContext(context);
	auto i64 = LLVMInt64TypeInContext(context);
	LLVMTypeRef parameters[] = { device, device, device, i32 };
	auto kernel = LLVMAddFunction(module, "authoredKernel", LLVMFunctionType(LLVMVoidTypeInContext(context), parameters, 4, 0));
	auto writer = LLVMCreateBuilderInContext(context);
	LLVMPositionBuilderAtEnd(writer, LLVMAppendBasicBlockInContext(context, kernel, "entry"));
	auto out = LLVMGetParam(kernel, 0), a = LLVMGetParam(kernel, 1), b = LLVMGetParam(kernel, 2), id = LLVMGetParam(kernel, 3);
	if (shape == "loaded") {
		a = LLVMBuildLoad2(writer, device, a, "loaded");
		LLVMSetAlignment(a, 8);
	}
	auto odd = LLVMBuildICmp(writer, LLVMIntNE, LLVMBuildAnd(writer, id, LLVMConstInt(i32, 1, 0), "bit"), LLVMConstInt(i32, 0, 0), "odd");
	auto picked = LLVMBuildSelect(writer, odd, a, b, "picked");
	LLVMValueRef index[] = { LLVMBuildZExt(writer, id, i64, "index") };
	auto element = LLVMBuildGEP2(writer, i32, picked, index, 1, "element");
	auto value = LLVMBuildLoad2(writer, i32, element, "value");
	LLVMSetAlignment(value, 4);
	auto store = LLVMBuildStore(writer, value, LLVMBuildGEP2(writer, i32, out, index, 1, "slot"));
	LLVMSetAlignment(store, 4);
	LLVMBuildRetVoid(writer);

	auto text = [&](const char* value) { return LLVMMDStringInContext(context, value, std::strlen(value)); };
	auto number = [&](unsigned value) { return LLVMConstInt(i32, value, 0); };
	auto bufferNode = [&](unsigned slot, const char* type, const char* name) {
		LLVMValueRef fields[] = { number(slot), text("air.buffer"), text("air.location_index"), number(slot), number(1),
			text("air.read_write"), text("air.arg_type_name"), text(type), text("air.arg_name"), text(name) };
		return LLVMMDNodeInContext(context, fields, 10);
	};
	LLVMValueRef textureFields[] = { number(1), text("air.texture"), text("air.location_index"), number(0), number(1),
		text("air.read"), text("air.arg_type_name"), text("texture2d<float, read>"), text("air.arg_name"), text("a") };
	LLVMValueRef positionFields[] = { number(3), text("air.thread_position_in_grid"), text("air.arg_type_name"), text("uint"),
		text("air.arg_name"), text("id") };
	LLVMValueRef arguments[] = {
		bufferNode(0, "int", "out"),
		shape == "texture" ? LLVMMDNodeInContext(context, textureFields, 10) : bufferNode(1, shape == "loaded" ? "Slot" : "int", "a"),
		bufferNode(2, "int", "b"),
		LLVMMDNodeInContext(context, positionFields, 6),
	};
	LLVMValueRef entry[] = { kernel, LLVMMDNodeInContext(context, nullptr, 0), LLVMMDNodeInContext(context, arguments, 4) };
	LLVMAddNamedMetadataOperand(module, "air.kernel", LLVMMDNodeInContext(context, entry, 3));

	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(module);
	Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Kernel, "authoredKernel", LLVMGetBufferStart(bitcode),
		LLVMGetBufferSize(bitcode));
	Iridium::SPIRV::Builder builder;
	builder.setVersion(1, 5);
	builder.requireCapability(Iridium::SPIRV::Capability::Shader);
	builder.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
	builder.requireCapability(Iridium::SPIRV::Capability::Int64);
	builder.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
	builder.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
	Iridium::OutputInfo info;
	translated.analyze(builder, info);
	size_t size;
	void* words = builder.finalize(size);
	FILE* output = std::fopen(argv[2], "wb");
	if (!output) {
		return 4;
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
