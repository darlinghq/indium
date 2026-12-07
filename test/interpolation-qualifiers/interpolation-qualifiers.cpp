// Copyright (C) 2026 Darling Developers
//
// A fragment input's interpolation qualifier must reach the SPIR-V input variable: [[flat]] as Flat,
// [[center_no_perspective]] as NoPerspective, [[centroid_perspective]] as Centroid, and both for
// [[centroid_no_perspective]]. An integer input is never interpolated, and Vulkan requires it to be
// decorated Flat whatever its descriptor says. Translates AIR written in the form Metal's compiler emits
// and checks the decorations of the input variable at each Location. With a path as its argument, it also
// writes the module there (for spirv-val).

#include "../../src/iridium/air.cpp"

#include <llvm-c/BitWriter.h>
#include <llvm-c/IRReader.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace {

const char* const ir = R"AIR(
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

%FragmentOut = type { <4 x float> }

define %FragmentOut @fragment_main(<4 x float> %smooth, <4 x float> %flat, <2 x float> %linear, float %centroid, <2 x float> %linearCentroid, i32 %index, <2 x i32> %unsignedPair) {
  %1 = fadd <4 x float> %smooth, %flat
  %2 = insertelement <4 x float> %1, float %centroid, i32 3
  %3 = insertvalue %FragmentOut undef, <4 x float> %2, 0
  ret %FragmentOut %3
}

!air.fragment = !{!0}

!0 = !{ptr @fragment_main, !1, !3}
!1 = !{!2}
!2 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!3 = !{!4, !5, !6, !7, !8, !9, !10}
!4 = !{i32 0, !"air.fragment_input", !"user(locn0)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"smooth"}
!5 = !{i32 1, !"air.fragment_input", !"user(locn1)", !"air.flat", !"air.arg_type_name", !"float4", !"air.arg_name", !"flat"}
!6 = !{i32 2, !"air.fragment_input", !"user(locn2)", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"linear"}
!7 = !{i32 3, !"air.fragment_input", !"user(locn3)", !"air.centroid", !"air.perspective", !"air.arg_type_name", !"float", !"air.arg_name", !"centroid"}
!8 = !{i32 4, !"air.fragment_input", !"user(locn4)", !"air.centroid", !"air.no_perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"linearCentroid"}
!9 = !{i32 5, !"air.fragment_input", !"user(locn5)", !"air.flat", !"air.arg_type_name", !"int", !"air.arg_name", !"index"}
!10 = !{i32 6, !"air.fragment_input", !"user(locn6)", !"air.center", !"air.perspective", !"air.arg_type_name", !"uint2", !"air.arg_name", !"unsignedPair"}
)AIR";

constexpr uint32_t opVariable = 59, opDecorate = 71;
constexpr uint32_t decorationNoPerspective = 13, decorationFlat = 14, decorationCentroid = 16, decorationLocation = 30;
constexpr uint32_t storageInput = 1;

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
	appendInteger<uint16_t>(out, payload.size());
	append(out, payload.data(), payload.size());
}

// The MTLB container AIR::Library reads, with every function entry pointing at the same module.
std::vector<uint8_t> makeLibrary(const std::vector<uint8_t>& bitcode, const std::vector<std::pair<std::string, uint8_t>>& functions) {
	std::vector<uint8_t> list;
	appendInteger<uint32_t>(list, functions.size());
	for (auto& [name, type]: functions) {
		std::vector<uint8_t> group, payload;
		payload.assign(name.begin(), name.end());
		payload.push_back(0);
		appendTag(group, "NAME", payload);
		appendTag(group, "TYPE", { type });
		payload.clear();
		appendInteger<uint64_t>(payload, bitcode.size());
		appendTag(group, "MDSZ", payload);
		appendTag(group, "OFFT", std::vector<uint8_t>(24, 0));
		append(group, "ENDT", 4);
		appendInteger<uint32_t>(list, group.size() + 4);
		append(list, group.data(), group.size());
	}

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

}

int main(int argc, char** argv) {
	if (!Iridium::DynamicLLVM::init()) {
		return 2;
	}

	LLVMContextRef context = LLVMContextCreate();
	LLVMMemoryBufferRef source = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir, std::strlen(ir), "interpolation-qualifiers");
	LLVMModuleRef module = nullptr;
	char* error = nullptr;
	if (LLVMParseIRInContext(context, source, &module, &error)) {
		std::printf("FAIL cannot parse the AIR: %s\n", error);
		return 1;
	}
	LLVMMemoryBufferRef bitcodeBuffer = LLVMWriteBitcodeToMemoryBuffer(module);
	auto bitcodeStart = reinterpret_cast<const uint8_t*>(LLVMGetBufferStart(bitcodeBuffer));
	std::vector<uint8_t> bitcode(bitcodeStart, bitcodeStart + LLVMGetBufferSize(bitcodeBuffer));
	LLVMDisposeMemoryBuffer(bitcodeBuffer);
	LLVMDisposeModule(module);
	LLVMContextDispose(context);

	auto library = makeLibrary(bitcode, { { "fragment_main", 1 } });

	std::vector<uint32_t> words;
	try {
		Iridium::AIR::Library lib(library.data(), library.size());
		Iridium::SPIRV::Builder builder;
		Iridium::OutputInfo outputInfo;
		lib.buildModule(builder, outputInfo);
		size_t size = 0;
		auto bytes = static_cast<uint32_t*>(builder.finalize(size));
		words.assign(bytes, bytes + size / 4);
		std::free(bytes);
	} catch (const std::exception& e) {
		std::printf("FAIL translation: %s\n", e.what());
		return 1;
	}

	// the module, for a manual spirv-val run
	if (argc > 1) {
		FILE* out = std::fopen(argv[1], "wb");
		if (!out || std::fwrite(words.data(), 4, words.size(), out) != words.size() || std::fclose(out) != 0) {
			std::printf("FAIL cannot write %s\n", argv[1]);
			return 1;
		}
	}

	std::map<uint32_t, uint32_t> storageClasses, locations;
	std::map<uint32_t, std::set<uint32_t>> decorations;
	for (size_t offset = 5; offset < words.size();) {
		uint32_t count = words[offset] >> 16, opcode = words[offset] & 0xffff;
		if (count == 0 || offset + count > words.size()) {
			std::printf("FAIL malformed SPIR-V\n");
			return 1;
		}
		if (opcode == opVariable) {
			storageClasses[words[offset + 2]] = words[offset + 3];
		} else if (opcode == opDecorate && count >= 3) {
			if (words[offset + 2] == decorationLocation && count >= 4) {
				locations[words[offset + 1]] = words[offset + 3];
			} else {
				decorations[words[offset + 1]].insert(words[offset + 2]);
			}
		}
		offset += count;
	}

	// the interpolation decorations of the input variable at each location
	std::map<uint32_t, std::set<uint32_t>> inputs;
	for (auto& [id, location]: locations) {
		if (storageClasses.count(id) && storageClasses[id] == storageInput) {
			std::set<uint32_t> interpolation;
			for (auto decoration: decorations[id]) {
				if (decoration == decorationNoPerspective || decoration == decorationFlat || decoration == decorationCentroid) {
					interpolation.insert(decoration);
				}
			}
			inputs[location] = interpolation;
		}
	}

	struct Expectation {
		uint32_t location;
		const char* what;
		std::set<uint32_t> decorations;
	} expectations[] = {
		{ 0, "a [[center_perspective]] float4 is interpolated as by default", {} },
		{ 1, "a [[flat]] float4 is Flat", { decorationFlat } },
		{ 2, "a [[center_no_perspective]] float2 is NoPerspective", { decorationNoPerspective } },
		{ 3, "a [[centroid_perspective]] float is Centroid", { decorationCentroid } },
		{ 4, "a [[centroid_no_perspective]] float2 is NoPerspective and Centroid", { decorationNoPerspective, decorationCentroid } },
		{ 5, "a [[flat]] int is Flat", { decorationFlat } },
		{ 6, "a uint2 without [[flat]] is Flat", { decorationFlat } },
	};

	unsigned failures = 0;
	for (auto& expectation: expectations) {
		bool found = inputs.count(expectation.location) != 0;
		bool ok = found && inputs[expectation.location] == expectation.decorations;
		std::printf("%s %s:", ok ? "PASS" : "FAIL", expectation.what);
		if (!found) {
			std::printf(" no input at location %u", expectation.location);
		}
		for (auto decoration: inputs[expectation.location]) {
			std::printf(" %s", decoration == decorationFlat ? "Flat" : decoration == decorationNoPerspective ? "NoPerspective" : "Centroid");
		}
		std::printf("\n");
		failures += !ok;
	}

	return failures ? 1 : 0;
}
