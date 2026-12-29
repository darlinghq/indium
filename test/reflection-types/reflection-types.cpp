// Copyright (C) 2026 Lubos Dolezel
#include <iridium/iridium.hpp>
#include <indium/indium.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

unsigned failures;

void check(bool value, const char* text) {
	std::printf("%s %s\n", value ? "PASS" : "FAIL", text);
	failures += !value;
}

const Iridium::StructMemberInfo* named(const std::vector<Iridium::StructMemberInfo>& members, const char* name) {
	for (const auto& member: members) if (member.name == name) return &member;
	return nullptr;
}

void checkNestedEncoders(const std::vector<char>& bytes) {
	Indium::init(nullptr, 0, false);
	{
		auto device = Indium::createSystemDefaultDevice();
		check(device != nullptr, "a Vulkan device is available for nested encoding");
		auto library = device ? device->newLibrary(bytes.data(), bytes.size()) : nullptr;
		auto function = library ? library->newFunction("nested") : nullptr;
		auto scene = function ? function->newArgumentEncoder(0) : nullptr;
		auto node = scene ? scene->newArgumentEncoder(0) : nullptr;
		auto material = node ? node->newArgumentEncoder(2) : nullptr;
		check(scene && scene->encodedLength() == 48 && scene->alignment() == 8,
			"the root encoder uses the reflected layout");
		check(node && node->encodedLength() == 24 && material && material->encodedLength() == 32,
			"nested encoders use the pointees' independent layouts");
		if (node && material) {
			check(!node->newArgumentEncoder(0), "a pointer to ordinary data has no nested encoder");
			auto storage = device->newBuffer(node->encodedLength(), Indium::ResourceOptions::StorageModeShared);
			auto pointee = device->newBuffer(material->encodedLength(), Indium::ResourceOptions::StorageModeShared);
			node->setArgumentBuffer(storage, 0);
			node->setBuffer(pointee, 0, 2);
			uint64_t address = 0;
			std::memcpy(&address, static_cast<const char*>(storage->contents()) + 16, sizeof(address));
			check(address && address == pointee->gpuAddress(), "the nested pointer is written at its documented byte offset");
		}
	}
	Indium::finit();
}

}

int main(int argc, char** argv) {
	if (argc != 2 || !Iridium::init()) return 2;
	std::ifstream input(argv[1], std::ios::binary);
	std::vector<char> bytes(std::istreambuf_iterator<char>(input), {});
	Iridium::OutputInfo output;
	size_t outputSize = 0;
	void* words = Iridium::translate(bytes.data(), bytes.size(), outputSize, output);
	check(words != nullptr, "the fixture translates");
	std::free(words);
	if (!words) return 1;

	const auto& nested = output.functionInfos.at("nested");
	check(nested.arguments.size() == 1, "built-ins are not resource arguments");
	const auto& scene = nested.arguments.front();
	check(scene.name == "scene" && scene.size == 48 && scene.alignment == 8
		&& scene.access == Iridium::StructMemberInfo::Access::ReadOnly, "buffer properties come from AIR");
	check(scene.bufferData.kind == Iridium::StructMemberInfo::Kind::Struct, "the buffer pointee is a struct");
	const auto* nodes = named(scene.bufferData.children, "nodes");
	check(nodes && nodes->kind == Iridium::StructMemberInfo::Kind::Pointer && nodes->offset == 0
		&& nodes->size == 24 && nodes->alignment == 8 && nodes->argumentBuffer, "a pointer to a nested argument buffer is reflected");
	const auto* node = nodes && !nodes->children.empty() ? &nodes->children.front() : nullptr;
	const auto* material = node ? named(node->children, "material") : nullptr;
	check(material && material->kind == Iridium::StructMemberInfo::Kind::Pointer
		&& !material->children.empty() && material->children.front().kind == Iridium::StructMemberInfo::Kind::Struct,
		"recursive pointer pointees are reflected");
	const auto* textures = named(scene.bufferData.children, "textures");
	check(textures && textures->kind == Iridium::StructMemberInfo::Kind::Array
		&& textures->arrayLength == 4 && textures->stride == 8 && textures->argumentIndex == 1
		&& textures->argumentIndexStride == 1 && textures->children.size() == 1
		&& textures->children.front().kind == Iridium::StructMemberInfo::Kind::Texture,
		"a resource array has its length, stride, index and element type");
	const auto* count = named(scene.bufferData.children, "count");
	check(count && count->offset == 40 && count->argumentIndex == 5, "a following member keeps its byte and argument indices");

	const auto& inlined = output.functionInfos.at("inlined").arguments.front().bufferData;
	const auto* inner = named(inlined.children, "inner");
	const auto* scale = named(inlined.children, "scale");
	check(inner && inner->kind == Iridium::StructMemberInfo::Kind::Struct && inner->children.size() == 3
		&& scale && scale->offset == 32, "inline structure metadata preserves the following member");

	const auto& writes = output.functionInfos.at("writes").arguments;
	check(writes.size() == 2 && writes[0].access == Iridium::StructMemberInfo::Access::ReadWrite
		&& writes[1].access == Iridium::StructMemberInfo::Access::ReadOnly, "buffer access is exact");
	checkNestedEncoders(bytes);
	return failures != 0;
}
