// Copyright (C) 2026 Lubos Dolezel
#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <llvm-c/BitWriter.h>
#include <llvm-c/IRReader.h>

// Authors a vertex function with a half2 varying and a fragment function that reads it, with no perspective
// correction, together with a half input, and returns a half4 color. Writes the SPIR-V Iridium translates each to.
static const char* const module = R"IR(
target triple = "air64-apple-macosx10.15.0"
%VertexOut = type { <4 x float>, <2 x half> }
%FragmentOut = type { <4 x half> }

define %VertexOut @authoredVertex(<4 x float> %attribute) {
  %low = shufflevector <4 x float> %attribute, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %narrow = fptrunc <2 x float> %low to <2 x half>
  %a = insertvalue %VertexOut undef, <4 x float> %attribute, 0
  %b = insertvalue %VertexOut %a, <2 x half> %narrow, 1
  ret %VertexOut %b
}

define %FragmentOut @authoredFragment(<2 x half> %coordinate, half %weight) {
  %x = extractelement <2 x half> %coordinate, i32 0
  %y = extractelement <2 x half> %coordinate, i32 1
  %scaled = fmul half %x, %weight
  %c0 = insertelement <4 x half> undef, half %scaled, i32 0
  %c1 = insertelement <4 x half> %c0, half %y, i32 1
  %c2 = insertelement <4 x half> %c1, half %weight, i32 2
  %c3 = insertelement <4 x half> %c2, half 0xH3C00, i32 3
  %r = insertvalue %FragmentOut undef, <4 x half> %c3, 0
  ret %FragmentOut %r
}

!0 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!1 = !{!"air.vertex_output", !"generated(10coordinateDv2_Dh)", !"air.arg_type_name", !"half2", !"air.arg_name", !"coordinate"}
!2 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"attribute"}
!3 = !{ptr @authoredVertex, !{!0, !1}, !{!2}}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"half4", !"air.arg_name", !"color"}
!5 = !{i32 0, !"air.fragment_input", !"generated(10coordinateDv2_Dh)", !"air.no_perspective", !"air.arg_type_name", !"half2", !"air.arg_name", !"coordinate"}
!6 = !{i32 1, !"air.fragment_input", !"generated(6weightDh)", !"air.arg_type_name", !"half", !"air.arg_name", !"weight"}
!7 = !{ptr @authoredFragment, !{!4}, !{!5, !6}}
!air.vertex = !{!3}
!air.fragment = !{!7}
)IR";

static bool translate(LLVMMemoryBufferRef bitcode, Iridium::AIR::Function::Type type, const char* name, const char* path) {
	Iridium::AIR::Function translated(type, name, LLVMGetBufferStart(bitcode), LLVMGetBufferSize(bitcode));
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
	FILE* output = std::fopen(path, "wb");
	if (!output) {
		std::free(words);
		return false;
	}
	std::fwrite(words, 1, size, output);
	std::fclose(output);
	std::free(words);
	return true;
}

int main(int argc, char** argv) try {
	if (argc != 3 || !Iridium::DynamicLLVM::init()) {
		return 2;
	}
	auto context = LLVMContextCreate();
	auto source = LLVMCreateMemoryBufferWithMemoryRangeCopy(module, std::strlen(module), "authored-half-interface");
	LLVMModuleRef parsed = nullptr;
	char* message = nullptr;
	if (LLVMParseIRInContext(context, source, &parsed, &message)) {
		std::fprintf(stderr, "%s\n", message);
		return 3;
	}
	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(parsed);
	bool written = translate(bitcode, Iridium::AIR::Function::Type::Vertex, "authoredVertex", argv[1]) &&
		translate(bitcode, Iridium::AIR::Function::Type::Fragment, "authoredFragment", argv[2]);
	LLVMDisposeMemoryBuffer(bitcode);
	LLVMDisposeModule(parsed);
	LLVMContextDispose(context);
	return written ? 0 : 3;
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
