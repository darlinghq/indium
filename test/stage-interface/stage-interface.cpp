// Copyright (C) 2026 Darling Developers
//
// A fragment function's inputs that name no location are paired with the vertex function's outputs by name and
// type (Metal does the same), so the translator records those varyings in FunctionInfo::stageInterface:
//  - the outputs of a vertex function and the stage-in of a fragment function, in declaration order with the
//    Location each has, and nothing else: not the position, not a fragment function's color outputs;
//  - with the name and the mangled type of the `generated(<length><name><type>)` key Metal's compiler gives such a
//    varying (the gopro_* cases are the descriptors of GoPro Player's vertexPassthrough and postRenderFromCube), so
//    that two spellings of one type are one type;
//  - nothing at all for a function with any other varying: [[user(locnN)]] or [[user(name)]], no key, a key of
//    another form, no air.arg_name. Such a function keeps its locations and is paired by
//    position, because relocating only some of its varyings could put two of them at one Location, and because
//    air.arg_type_name alone is a spelling, not a type;
//  - a point size output is no varying: it has no Location and does not change how the others are paired.
// The AIR is written by hand in the form Metal's compiler emits, with only the descriptors a case is about.

#include "../../src/iridium/air.cpp"
#include <llvm-c/BitWriter.h>
#include <llvm-c/IRReader.h>
#include <cstdio>
#include <cstring>

namespace {

struct Field {
	std::string name, type;
	uint32_t location;
	bool operator==(const Field& other) const { return name == other.name && type == other.type && location == other.location; }
};

struct Case {
	std::string function;
	bool vertex;
	// the descriptors of the varyings after the position (outputs of a vertex function, inputs of a fragment function)
	std::vector<std::string> varyings;
	std::vector<Field> expected;
};

// a varying descriptor: `key` is its extra key (or empty), after the other keys if `keyLast`, `named` whether it has
// air.arg_name (the translator itself needs air.arg_type_name, which is `typeName`)
std::string varying(bool vertex, const std::string& key, const std::string& varyingName, bool named = true, bool keyLast = false, const std::string& typeName = "float4") {
	std::string result = vertex ? R"(!"air.vertex_output")" : R"(i32 0, !"air.fragment_input")";
	if (!key.empty() && !keyLast) {
		result += ", !\"" + key + "\"";
	}
	result += ", !\"air.arg_type_name\", !\"" + typeName + "\"";
	if (named) {
		result += ", !\"air.arg_name\", !\"" + varyingName + "\"";
	}
	if (!key.empty() && keyLast) {
		result += ", !\"" + key + "\"";
	}
	return result;
}

// the varying `float4 name` with the key Metal's compiler generates for it
std::string generated(bool vertex, const std::string& name) {
	return varying(vertex, "generated(" + std::to_string(name.size()) + name + "Dv4_f)", name);
}

// the AIR of every case, as one module
std::string moduleOf(const std::vector<Case>& cases) {
	std::string ir = "target triple = \"air64-apple-macosx10.15.0\"\n";
	std::string metadata, vertexList, fragmentList;
	unsigned next = 0;
	auto node = [&](const std::string& body) {
		metadata += "!" + std::to_string(next) + " = !{" + body + "}\n";
		return "!" + std::to_string(next++);
	};
	for (size_t c = 0; c < cases.size(); ++c) {
		const auto& test = cases[c];
		std::string vec = "<4 x float>";
		std::string fields, returnType = "%R" + std::to_string(c);
		std::string body, parameters, returnNodes, parameterNodes;
		if (test.vertex) {
			for (size_t i = 0; i <= test.varyings.size(); ++i) {
				fields += (i ? ", " : "") + vec;
			}
			std::string previous = "undef";
			for (size_t i = 0; i <= test.varyings.size(); ++i) {
				std::string result = "%v" + std::to_string(i);
				body += "  " + result + " = insertvalue " + returnType + " " + previous + ", " + vec + " zeroinitializer, " + std::to_string(i) + "\n";
				previous = result;
			}
			body += "  ret " + returnType + " " + previous + "\n";
			returnNodes = node(R"(!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position")");
			for (const auto& v: test.varyings) {
				returnNodes += ", " + node(v);
			}
		} else {
			fields = vec;
			for (size_t i = 0; i < test.varyings.size(); ++i) {
				parameters += (i ? ", " : "") + vec + " %a" + std::to_string(i);
				parameterNodes += (i ? ", " : "") + node(test.varyings[i]);
			}
			body = "  %r = insertvalue " + returnType + " undef, " + vec + " zeroinitializer, 0\n  ret " + returnType + " %r\n";
			returnNodes = node(R"(!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color")");
		}
		ir += returnType + " = type { " + fields + " }\n";
		ir += "define " + returnType + " @" + test.function + "(" + parameters + ") {\n" + body + "}\n";
		auto function = node("ptr @" + test.function + ", " + node(returnNodes) + ", " + node(parameterNodes));
		(test.vertex ? vertexList : fragmentList) += (test.vertex ? vertexList : fragmentList).empty() ? function : ", " + function;
	}
	return ir + metadata + "!air.vertex = !{" + vertexList + "}\n!air.fragment = !{" + fragmentList + "}\n";
}

void append(std::vector<uint8_t>& out, const void* data, size_t size) {
	auto bytes = static_cast<const uint8_t*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

template<typename T>
void appendInteger(std::vector<uint8_t>& out, T value) {
	append(out, &value, sizeof(value));
}

void appendTag(std::vector<uint8_t>& out, const char* tag, const std::vector<uint8_t>& payload) {
	append(out, tag, 4);
	appendInteger<uint16_t>(out, payload.size());
	append(out, payload.data(), payload.size());
}

// The MTLB container AIR::Library reads, with every function entry pointing at the same module.
std::vector<uint8_t> makeLibrary(const std::vector<uint8_t>& bitcode, const std::vector<Case>& cases) {
	std::vector<uint8_t> list;
	appendInteger<uint32_t>(list, cases.size());
	for (const auto& test: cases) {
		std::vector<uint8_t> group, payload(test.function.begin(), test.function.end());
		payload.push_back(0);
		appendTag(group, "NAME", payload);
		appendTag(group, "TYPE", { static_cast<uint8_t>(test.vertex ? 0 : 1) });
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

int main() {
	if (!Iridium::DynamicLLVM::init()) {
		return 2;
	}

	const std::vector<Field> none;
	const std::vector<Case> cases {
		{ "vertex_paired", true, { generated(true, "texcoord"), generated(true, "tint") }, { { "texcoord", "Dv4_f", 0 }, { "tint", "Dv4_f", 1 } } },
		{ "vertex_locn", true, { generated(true, "texcoord"), varying(true, "user(locn3)", "tint") }, none },
		{ "vertex_user_name", true, { generated(true, "texcoord"), varying(true, "user(tint)", "tint") }, none },
		{ "vertex_user_last", true, { generated(true, "texcoord"), varying(true, "user(locn3)", "tint", true, true) }, none },
		{ "vertex_unnamed", true, { generated(true, "texcoord"), varying(true, "generated(4tintDv4_f)", "tint", false) }, none },
		{ "vertex_no_key", true, { generated(true, "texcoord"), varying(true, "", "tint") }, none },
		{ "vertex_point_size", true, { generated(true, "texcoord"), R"(!"air.point_size", !"air.arg_type_name", !"float", !"air.arg_name", !"size")" }, { { "texcoord", "Dv4_f", 0 } } },
		{ "fragment_paired", false, { generated(false, "position"), generated(false, "texcoord") }, { { "position", "Dv4_f", 0 }, { "texcoord", "Dv4_f", 1 } } },
		{ "fragment_locn", false, { generated(false, "texcoord"), varying(false, "user(locn1)", "tint") }, none },
		{ "fragment_user_name", false, { generated(false, "texcoord"), varying(false, "user(tint)", "tint") }, none },
		{ "fragment_user_last", false, { generated(false, "texcoord"), varying(false, "user(locn1)", "tint", true, true) }, none },
		{ "fragment_unnamed", false, { generated(false, "texcoord"), varying(false, "generated(4tintDv4_f)", "tint", false) }, none },
		{ "fragment_no_key", false, { generated(false, "texcoord"), varying(false, "", "tint") }, none },
		{ "gopro_vertex", true, { varying(true, "generated(8texcoordDv2_f)", "texcoord", true, false, "float2") }, { { "texcoord", "Dv2_f", 0 } } },
		{ "gopro_fragment", false, { varying(false, "generated(8positionDv2_f)", "position", true, false, "float2"), varying(false, "generated(8texcoordDv2_f)", "texcoord", true, false, "float2") }, { { "position", "Dv2_f", 0 }, { "texcoord", "Dv2_f", 1 } } },
		// the type is the mangled one however the source spelled it, and a different type stays different
		{ "vertex_spelled", true, { varying(true, "generated(2uvDv2_f)", "uv", true, false, "vector_float2"), varying(true, "generated(2uvDv3_f)", "uv", true, false, "float3") }, { { "uv", "Dv2_f", 0 }, { "uv", "Dv3_f", 1 } } },
		// a key that is not <length><name><type> is not one the pairing can go by
		{ "vertex_wrong_length", true, { generated(true, "texcoord"), varying(true, "generated(3uvDv2_f)", "uv", true, false, "float2") }, none },
		{ "vertex_no_type", true, { generated(true, "texcoord"), varying(true, "generated(4tint)", "tint") }, none },
		{ "vertex_placeholder", true, { generated(true, "texcoord"), varying(true, "generated(__air_placeholder__)", "tint") }, none },
	};

	auto ir = moduleOf(cases);
	LLVMContextRef context = LLVMContextCreate();
	LLVMMemoryBufferRef source = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir.data(), ir.size(), "stage-interface");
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

	auto library = makeLibrary(bitcode, cases);
	Iridium::OutputInfo outputInfo;
	try {
		Iridium::AIR::Library lib(library.data(), library.size());
		Iridium::SPIRV::Builder builder;
		lib.buildModule(builder, outputInfo);
	} catch (const std::exception& e) {
		std::printf("FAIL translation: %s\n", e.what());
		return 1;
	}

	unsigned failures = 0;
	for (const auto& test: cases) {
		std::vector<Field> got;
		for (const auto& field: outputInfo.functionInfos[test.function].stageInterface) {
			got.push_back({ field.name, field.type, field.location });
		}
		bool ok = got == test.expected;
		std::printf("%s %s records %zu varyings (expected %zu)\n", ok ? "PASS" : "FAIL", test.function.c_str(), got.size(), test.expected.size());
		failures += !ok;
	}
	return failures ? 1 : 0;
}
