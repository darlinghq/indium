// Copyright (C) 2026 Lubos Dolezel
//
// The record the translation store keeps in a file:
//  - every field of Iridium's OutputInfo survives encoding and decoding, for a record made by hand with a
//    value in every field and for the real translations of the libraries named on the command line;
//  - one translation always gives the same bytes;
//  - what is not a valid record for the key is refused, and never crashes the decoder: a truncated record,
//    a changed byte anywhere, another key, another layout version, and records whose checksum is right
//    but whose contents are not (a count larger than the file, an enumerator that does not exist, bytes
//    after the last field, a module that is not SPIR-V).

#include <indium/translation-record.private.hpp>
#include <indium/sha256.private.hpp>
#include <iridium/iridium.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

std::vector<uint8_t> readAll(const char* path) {
	std::vector<uint8_t> bytes;
	if (auto file = std::fopen(path, "rb")) {
		uint8_t buffer[4096];
		size_t count;
		while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
			bytes.insert(bytes.end(), buffer, buffer + count);
		}
		std::fclose(file);
	}
	return bytes;
}

constexpr size_t headerSize = 88;

// A record whose header matches `payload`, as the encoder would have made it.
std::vector<uint8_t> seal(const Indium::Sha256Digest& key, const std::vector<uint8_t>& original, const std::vector<uint8_t>& payload) {
	std::vector<uint8_t> out(original.begin(), original.begin() + headerSize);
	uint64_t size = payload.size();
	for (int i = 0; i < 8; ++i) {
		out[48 + i] = static_cast<uint8_t>(size >> (i * 8));
	}
	auto digest = Indium::Sha256::of(payload.data(), payload.size());
	memcpy(&out[56], digest.data(), digest.size());
	out.insert(out.end(), payload.begin(), payload.end());
	(void)key;
	return out;
}

bool accepts(const Indium::Sha256Digest& key, const std::vector<uint8_t>& bytes) {
	Indium::TranslationCache::Entry entry;
	uint64_t nanos = 0;
	return Indium::TranslationRecord::decode(key, bytes.data(), bytes.size(), entry, nanos);
}

Indium::TranslationCache::Entry handMade() {
	using namespace Iridium;
	Indium::TranslationCache::Entry entry;
	entry.spirv = { 0x03, 0x02, 0x23, 0x07, 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };

	FunctionInfo vertex;
	vertex.type = FunctionType::PostTessellationVertex;
	vertex.patchTopology = PatchTopology::Triangle;
	vertex.patchControlPointCount = 3;
	vertex.patchIDPatchLocation = 17;
	vertex.instanceIDPatchLocation = 19;
	vertex.baseInstancePatchLocation = 20;
	vertex.functionConstants.push_back(FunctionConstantInfo { "flag", FunctionConstantInfo::Type::Bool, 7, 11, 12 });
	vertex.functionConstants.push_back(FunctionConstantInfo { "scale", FunctionConstantInfo::Type::Float, 8, 13, 14, { 15, 16 } });
	vertex.functionConstants[0].required = false;
	vertex.bindings.push_back(BindingInfo { BindingType::Texture, 3, 5, TextureAccessType::ReadWrite, 9, true, 16, false, 5 });
	vertex.bindings.push_back(BindingInfo { BindingType::VertexInput, 1, 2, TextureAccessType::Sample, 0, false });
	vertex.embeddedSamplers.push_back(EmbeddedSampler {
		EmbeddedSampler::AddressMode::MirrorRepeat, EmbeddedSampler::AddressMode::ClampToBorderColor, EmbeddedSampler::AddressMode::Repeat,
		EmbeddedSampler::Filter::Linear, EmbeddedSampler::Filter::Nearest, EmbeddedSampler::MipFilter::Linear,
		true, EmbeddedSampler::CompareFunction::Never, 16, EmbeddedSampler::BorderColor::OpaqueWhite, 0.5f, 12.25f });
	ArgumentInfo argument;
	argument.type = BindingType::Buffer;
	argument.index = 4;
	argument.name = "uniforms";
	argument.typeName = "Uniforms";
	argument.size = 64;
	argument.alignment = 16;
	argument.members.push_back(StructMemberInfo { 32, "float4", "color" });
	argument.members.push_back(StructMemberInfo { 48, "int", "count" });
	argument.access = StructMemberInfo::Access::ReadOnly;
	argument.active = false;
	argument.bufferData.kind = StructMemberInfo::Kind::Struct;
	argument.bufferData.typeName = "Uniforms";
	argument.bufferData.size = 64;
	argument.bufferData.alignment = 16;
	StructMemberInfo array;
	array.kind = StructMemberInfo::Kind::Array;
	array.name = "values";
	array.typeName = "array<float4, 2>";
	array.offset = 16;
	array.size = 32;
	array.alignment = 16;
	array.arrayLength = 2;
	array.stride = 16;
	array.argumentIndex = 3;
	array.argumentIndexStride = 1;
	array.children.push_back(StructMemberInfo { 0, "float4", "" });
	argument.bufferData.children.push_back(array);
	vertex.arguments.push_back(argument);
	ArgumentBufferInfo argumentBuffer;
	argumentBuffer.index = 6;
	argumentBuffer.name = "resources";
	argumentBuffer.encodedLength = 24;
	argumentBuffer.alignment = 8;
	ArgumentBufferMemberInfo texture;
	texture.name = "texture";
	texture.kind = ArgumentBufferMemberKind::Texture;
	texture.id = 2;
	texture.arrayLength = 2;
	texture.offset = 8;
	texture.textureAccessType = TextureAccessType::Read;
	ArgumentBufferMemberInfo pointer;
	pointer.name = "nested";
	pointer.kind = ArgumentBufferMemberKind::Pointer;
	pointer.writable = true;
	pointer.nestedArgumentBuffer = std::make_shared<ArgumentBufferInfo>();
	pointer.nestedArgumentBuffer->encodedLength = 16;
	pointer.nestedArgumentBuffer->alignment = 16;
	argumentBuffer.members = { texture, pointer };
	vertex.argumentBuffers.push_back(argumentBuffer);
	vertex.stageInterface.push_back(Iridium::FunctionInfo::StageInterfaceField { "position", "Dv4_f", 0 });
	vertex.stageInterface.push_back(Iridium::FunctionInfo::StageInterfaceField { "uv", "Dv2_f", 3 });
	vertex.maxTotalThreadsPerThreadgroup = 1024;
	vertex.stageInRegionSpecializationIDs = std::array<uint32_t, 6> { 1, 2, 3, 4, 5, 6 };
	vertex.readsStageInRegion = true;
	vertex.gridSizeSpecializationIDs = std::array<uint32_t, 3> { 7, 8, 9 };
	vertex.numSamplesSpecializationID = 21;
	vertex.textureFlags = FunctionInfo::TextureFlags { 32, 48, 36, 64 };
	entry.outputInfo.functionInfos["vertex_main"] = vertex;

	FunctionInfo kernel;
	kernel.type = FunctionType::Kernel;
	kernel.stageInRegionSpecializationIDs = std::array<uint32_t, 6> { 131075, 131076, 131077, 131078, 131079, 131080 };
	kernel.threadgroupArguments.push_back(FunctionInfo::ThreadgroupArgumentInfo { 3, 21, 16 });
	kernel.threadgroupArguments.push_back(FunctionInfo::ThreadgroupArgumentInfo { 0, 18, 4 });
	kernel.staticThreadgroupMemoryLength = 256;
	kernel.imageblock = FunctionInfo::ImageblockInfo { 22, 23, 24, 16 };
	entry.outputInfo.functionInfos["a_kernel"] = kernel;
	FunctionInfo tile;
	tile.type = FunctionType::Kernel;
	tile.implicitImageblock = true;
	tile.tileAttachments.push_back(FunctionInfo::TileAttachmentInfo { 1, 127, 16, 8, "half4", "color" });
	entry.outputInfo.functionInfos["tile"] = tile;
	FunctionInfo mesh;
	mesh.type = FunctionType::Mesh;
	mesh.payloadMemoryLength = 80;
	mesh.payloadMemoryAlignment = 16;
	mesh.meshSharedMemoryLength = 32;
	mesh.stageInterface.push_back({ "color", "Dv4_f", 0, true });
	entry.outputInfo.functionInfos["mesh"] = mesh;
	FunctionInfo object;
	object.type = FunctionType::Object;
	object.maxTotalThreadsPerThreadgroup = 64;
	object.maxTotalThreadgroupsPerMeshGrid = 8;
	entry.outputInfo.functionInfos["object"] = object;
	return entry;
}

void testHandMade() {
	auto key = Indium::Sha256::of("key", 3);
	auto entry = handMade();
	auto bytes = Indium::TranslationRecord::encode(key, entry, 123456789);
	report(Indium::TranslationRecord::encode(key, entry, 123456789) == bytes, "encoding is deterministic");

	Indium::TranslationCache::Entry decoded;
	uint64_t nanos = 0;
	bool ok = Indium::TranslationRecord::decode(key, bytes.data(), bytes.size(), decoded, nanos);
	report(ok, "a record decodes");
	report(nanos == 123456789, "the translation time comes back");
	report(decoded.spirv == entry.spirv, "the module comes back");
	report(Indium::TranslationRecord::encode(key, decoded, nanos) == bytes, "what comes back encodes to the same bytes");

	// spot checks, so that a field left out of both directions cannot hide behind the comparison above
	const auto& vertex = decoded.outputInfo.functionInfos.at("vertex_main");
	report(vertex.type == Iridium::FunctionType::PostTessellationVertex && vertex.patchTopology == Iridium::PatchTopology::Triangle
		&& vertex.patchControlPointCount == 3 && vertex.patchIDPatchLocation == 17
		&& vertex.instanceIDPatchLocation == 19 && vertex.baseInstancePatchLocation == 20,
		"post-tessellation patch information and IDs");
	report(vertex.functionConstants.size() == 2 && vertex.functionConstants[1].name == "scale" &&
		vertex.functionConstants[1].type == Iridium::FunctionConstantInfo::Type::Float && vertex.functionConstants[1].index == 8 &&
		vertex.functionConstants[1].specializationID == 13 && vertex.functionConstants[1].definedSpecializationID == 14 &&
		vertex.functionConstants[1].componentSpecializationIDs == std::vector<uint32_t>({ 15, 16 }) && vertex.functionConstants[0].componentSpecializationIDs.empty()
		&& !vertex.functionConstants[0].required && vertex.functionConstants[1].required, "function constants");
	report(vertex.bindings.size() == 2 && vertex.bindings[0].type == Iridium::BindingType::Texture && vertex.bindings[0].index == 3 &&
		vertex.bindings[0].internalIndex == 5 && vertex.bindings[0].textureAccessType == Iridium::TextureAccessType::ReadWrite &&
		vertex.bindings[0].embeddedSamplerIndex == 9 && vertex.bindings[0].texelBuffer && vertex.bindings[0].arraySize == 16 && vertex.bindings[1].arraySize == 1 &&
		vertex.bindings[0].arrayLength == 5 && vertex.bindings[1].arrayLength == 1, "bindings");
	report(vertex.embeddedSamplers.size() == 1 && vertex.embeddedSamplers[0].widthAddressMode == Iridium::EmbeddedSampler::AddressMode::MirrorRepeat &&
		vertex.embeddedSamplers[0].compareFunction == Iridium::EmbeddedSampler::CompareFunction::Never && vertex.embeddedSamplers[0].anisotropyLevel == 16 &&
		vertex.embeddedSamplers[0].lodMax == 12.25f && vertex.embeddedSamplers[0].usesNormalizedCoordinates, "embedded samplers");
	report(vertex.arguments.size() == 1 && vertex.arguments[0].name == "uniforms" && vertex.arguments[0].typeName == "Uniforms" && vertex.arguments[0].size == 64 &&
		vertex.arguments[0].alignment == 16 && vertex.arguments[0].members.size() == 2 && vertex.arguments[0].members[1].name == "count" &&
		vertex.arguments[0].members[1].offset == 48 && vertex.arguments[0].access == Iridium::StructMemberInfo::Access::ReadOnly
		&& !vertex.arguments[0].active && vertex.arguments[0].bufferData.kind == Iridium::StructMemberInfo::Kind::Struct
		&& vertex.arguments[0].bufferData.children.size() == 1
		&& vertex.arguments[0].bufferData.children[0].kind == Iridium::StructMemberInfo::Kind::Array
		&& vertex.arguments[0].bufferData.children[0].arrayLength == 2
		&& vertex.arguments[0].bufferData.children[0].stride == 16
		&& vertex.arguments[0].bufferData.children[0].argumentIndex == 3
		&& vertex.arguments[0].bufferData.children[0].argumentIndexStride == 1, "arguments and their recursive members");
	report(vertex.argumentBuffers.size() == 1 && vertex.argumentBuffers[0].name == "resources"
		&& vertex.argumentBuffers[0].encodedLength == 24 && vertex.argumentBuffers[0].members.size() == 2
		&& vertex.argumentBuffers[0].members[0].textureAccessType == Iridium::TextureAccessType::Read
		&& vertex.argumentBuffers[0].members[1].nestedArgumentBuffer
		&& vertex.argumentBuffers[0].members[1].nestedArgumentBuffer->alignment == 16,
		"argument buffers and their nested layouts");
	report(vertex.stageInterface.size() == 2 && vertex.stageInterface[1].name == "uv" && vertex.stageInterface[1].type == "Dv2_f" && vertex.stageInterface[1].location == 3 && vertex.stageInterface[0].name == "position", "stage interface");
	const auto& threadgroupArguments = decoded.outputInfo.functionInfos.at("a_kernel").threadgroupArguments;
	report(threadgroupArguments.size() == 2 && threadgroupArguments[0].index == 3 && threadgroupArguments[0].specializationID == 21 &&
		threadgroupArguments[0].elementSize == 16 && threadgroupArguments[1].index == 0 && vertex.threadgroupArguments.empty(), "threadgroup memory arguments");
	report(vertex.maxTotalThreadsPerThreadgroup == 1024 && vertex.stageInRegionSpecializationIDs && (*vertex.stageInRegionSpecializationIDs)[5] == 6, "thread limit and stage-in region");
	const auto& kernel = decoded.outputInfo.functionInfos.at("a_kernel");
	report(kernel.staticThreadgroupMemoryLength == 256 && kernel.imageblock && kernel.imageblock->sampleLength == 16
		&& kernel.imageblock->widthSpecializationID == 22 && kernel.imageblock->heightSpecializationID == 23
		&& kernel.imageblock->wordCountSpecializationID == 24, "explicit imageblock and static threadgroup memory");
	const auto& tile = decoded.outputInfo.functionInfos.at("tile");
	report(tile.implicitImageblock && !tile.imageblock && tile.tileAttachments.size() == 1
		&& tile.tileAttachments[0].attachment == 1 && tile.tileAttachments[0].textureIndex == 127
		&& tile.tileAttachments[0].offset == 16 && tile.tileAttachments[0].size == 8
		&& tile.tileAttachments[0].typeName == "half4" && tile.tileAttachments[0].name == "color",
		"tile imageblock attachment");
	const auto& mesh = decoded.outputInfo.functionInfos.at("mesh");
	report(mesh.type == Iridium::FunctionType::Mesh && mesh.payloadMemoryLength == 80
		&& mesh.payloadMemoryAlignment == 16 && mesh.meshSharedMemoryLength == 32
		&& mesh.stageInterface.size() == 1 && mesh.stageInterface[0].perPrimitive,
		"mesh payload, shared memory and per-primitive output");
	const auto& object = decoded.outputInfo.functionInfos.at("object");
	report(object.type == Iridium::FunctionType::Object && object.maxTotalThreadsPerThreadgroup == 64
		&& object.maxTotalThreadgroupsPerMeshGrid == 8, "object threadgroup and grid limits");
	report(vertex.readsStageInRegion && !kernel.readsStageInRegion && decoded.outputInfo.functionInfos.size() == 5,
		"the stage-in region buffer flag survives and stays absent where unused");
	report(kernel.stageInRegionSpecializationIDs == entry.outputInfo.functionInfos.at("a_kernel").stageInRegionSpecializationIDs
		&& !tile.stageInRegionSpecializationIDs, "standalone stage-in region constants survive the record");
	report(vertex.textureFlags && vertex.textureFlags->pushConstantOffset == 32 && vertex.textureFlags->pushConstantSize == 48 && vertex.textureFlags->nullMaskOffset == 36 &&
		vertex.textureFlags->srgbWriteMaskOffset == 64 && !decoded.outputInfo.functionInfos.at("a_kernel").textureFlags, "texture flags survive and absent ones stay absent");
	report(vertex.gridSizeSpecializationIDs && (*vertex.gridSizeSpecializationIDs)[2] == 9 && !decoded.outputInfo.functionInfos.at("a_kernel").gridSizeSpecializationIDs, "grid size constants survive and absent ones stay absent");
	report(vertex.numSamplesSpecializationID == 21u && !decoded.outputInfo.functionInfos.at("a_kernel").numSamplesSpecializationID, "the sample count constant survives and an absent one stays absent");
}

void testRefusals(const Indium::Sha256Digest& key, const std::vector<uint8_t>& bytes, const std::string& name) {
	report(accepts(key, bytes), name + ": the record is valid");

	auto other = Indium::Sha256::of("other", 5);
	report(!accepts(other, bytes), name + ": a record for another key is refused");

	bool truncated = true;
	for (size_t length = 0; length < bytes.size(); length += 1 + length / 64) {
		truncated = truncated && !accepts(key, std::vector<uint8_t>(bytes.begin(), bytes.begin() + length));
	}
	report(truncated, name + ": every truncation is refused");

	bool flipped = true;
	for (size_t i = 0; i < bytes.size(); i += 1 + i / 128) {
		auto copy = bytes;
		copy[i] ^= 0x10;
		flipped = flipped && !accepts(key, copy);
	}
	report(flipped, name + ": a changed byte anywhere is refused");

	auto extended = bytes;
	extended.push_back(0);
	report(!accepts(key, extended), name + ": a byte after the record is refused");

	auto version = bytes;
	version[8] += 1;
	report(!accepts(key, version), name + ": another layout version is refused");

	auto versionOne = bytes;
	versionOne[8] = 1;
	report(!accepts(key, versionOne), name + ": a record of layout version 1, from before the stage interface, is refused");

	// checksum right, contents wrong
	std::vector<uint8_t> payload(bytes.begin() + headerSize, bytes.end());
	auto trailing = payload;
	trailing.push_back(7);
	report(!accepts(key, seal(key, bytes, trailing)), name + ": bytes after the last field are refused");

	auto notSpirv = payload;
	notSpirv[16] ^= 0xff;  // the first byte of the module, after the translation time and the module's size
	report(!accepts(key, seal(key, bytes, notSpirv)), name + ": a module without the SPIR-V magic is refused");

	auto hugeModule = payload;
	for (int i = 0; i < 8; ++i) {
		hugeModule[8 + i] = 0xff;
	}
	report(!accepts(key, seal(key, bytes, hugeModule)), name + ": a module size beyond the record is refused");

	// the function count follows the module
	uint64_t moduleSize = 0;
	for (int i = 0; i < 8; ++i) {
		moduleSize |= uint64_t(payload[8 + i]) << (i * 8);
	}
	auto hugeCount = payload;
	for (int i = 0; i < 4; ++i) {
		hugeCount[16 + moduleSize + i] = 0xff;
	}
	report(!accepts(key, seal(key, bytes, hugeCount)), name + ": a function count beyond the record is refused");
}

void testLibrary(const char* path) {
	auto data = readAll(path);
	std::string name = std::strrchr(path, '/') ? std::strrchr(path, '/') + 1 : path;
	if (data.empty()) {
		report(false, name + ": the library can be read");
		return;
	}

	Indium::TranslationCache::Entry first, second;
	for (auto* entry: { &first, &second }) {
		size_t size = 0;
		void* module = Iridium::translate(data.data(), data.size(), size, entry->outputInfo);
		if (!module) {
			report(false, name + ": the library translates");
			return;
		}
		entry->spirv.assign(static_cast<uint8_t*>(module), static_cast<uint8_t*>(module) + size);
		free(module);
	}
	report(first.spirv == second.spirv, name + ": two translations give the same module");

	auto key = Indium::Sha256::of(data.data(), data.size());
	auto bytes = Indium::TranslationRecord::encode(key, first, 42);
	report(bytes == Indium::TranslationRecord::encode(key, second, 42), name + ": and the same record");

	Indium::TranslationCache::Entry decoded;
	uint64_t nanos = 0;
	bool ok = Indium::TranslationRecord::decode(key, bytes.data(), bytes.size(), decoded, nanos);
	report(ok && decoded.spirv == first.spirv && decoded.outputInfo.functionInfos.size() == first.outputInfo.functionInfos.size(), name + ": the record decodes to the translation");
	report(ok && Indium::TranslationRecord::encode(key, decoded, 42) == bytes, name + ": and encodes again to the same bytes");
	size_t interfaceFields = 0;
	for (const auto& [function, info]: decoded.outputInfo.functionInfos) {
		interfaceFields += info.stageInterface.size();
	}
	size_t expectedFields = 0;
	for (const auto& [function, info]: first.outputInfo.functionInfos) {
		expectedFields += info.stageInterface.size();
	}
	report(interfaceFields == expectedFields, name + ": and keeps the stage interface (" + std::to_string(expectedFields) + " fields)");
	testRefusals(key, bytes, name);
}

}

int main(int argc, char** argv) {
	testHandMade();
	{
		auto key = Indium::Sha256::of("key", 3);
		testRefusals(key, Indium::TranslationRecord::encode(key, handMade(), 1), "hand-made record");
	}
	if (!Iridium::init()) {
		std::printf("no libLLVM\n");
		return 77;
	}
	for (int i = 1; i < argc; ++i) {
		testLibrary(argv[i]);
	}
	Iridium::finit();
	std::printf("%u failure(s)\n", failures);
	return failures ? 1 : 0;
}
