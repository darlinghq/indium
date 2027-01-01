// Copyright (C) 2026 Lubos Dolezel

#include <indium/translation-record.private.hpp>
#include <indium/cache-files.private.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <string>

namespace {

using namespace Indium::CacheFiles;

constexpr char magic[8] = { 'I', 'N', 'D', 'T', 'R', '\0', '\0', '\0' };
constexpr size_t headerSize = 88;  // magic 8, layout version 4, header size 4, key 32, payload size 8, payload SHA-256 32

// Which values each of Iridium's enumerations has. Every switch names all of its enumerators and is an error
// (not a warning) when one is missing, so an enumerator added to Iridium stops this from compiling until it is
// listed here, instead of every record that holds it being refused for good.
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
bool known(Iridium::FunctionType value) {
	switch (value) {
		case Iridium::FunctionType::Vertex:
		case Iridium::FunctionType::Fragment:
		case Iridium::FunctionType::Kernel:
		case Iridium::FunctionType::Visible:
		case Iridium::FunctionType::Mesh:
		case Iridium::FunctionType::Object:
		case Iridium::FunctionType::PostTessellationVertex:
			return true;
	}
	return false;
}

bool known(Iridium::PatchTopology value) {
	switch (value) {
		case Iridium::PatchTopology::None:
		case Iridium::PatchTopology::Triangle:
		case Iridium::PatchTopology::Quad:
			return true;
	}
	return false;
}

bool known(Iridium::BindingType value) {
	switch (value) {
		case Iridium::BindingType::Buffer:
		case Iridium::BindingType::Texture:
		case Iridium::BindingType::Sampler:
		case Iridium::BindingType::VertexInput:
		case Iridium::BindingType::InputAttachment:
			return true;
	}
	return false;
}

bool known(Iridium::TextureAccessType value) {
	switch (value) {
		case Iridium::TextureAccessType::Sample:
		case Iridium::TextureAccessType::Read:
		case Iridium::TextureAccessType::Write:
		case Iridium::TextureAccessType::ReadWrite:
		case Iridium::TextureAccessType::Fetch:
			return true;
	}
	return false;
}

bool known(Iridium::ArgumentBufferMemberKind value) {
	switch (value) {
		case Iridium::ArgumentBufferMemberKind::Texture:
		case Iridium::ArgumentBufferMemberKind::Sampler:
		case Iridium::ArgumentBufferMemberKind::Pointer:
		case Iridium::ArgumentBufferMemberKind::Data:
			return true;
	}
	return false;
}

bool known(Iridium::FunctionConstantInfo::Type value) {
	switch (value) {
		case Iridium::FunctionConstantInfo::Type::Bool:
		case Iridium::FunctionConstantInfo::Type::Int:
		case Iridium::FunctionConstantInfo::Type::UInt:
		case Iridium::FunctionConstantInfo::Type::Float:
		case Iridium::FunctionConstantInfo::Type::Short:
		case Iridium::FunctionConstantInfo::Type::UShort:
		case Iridium::FunctionConstantInfo::Type::Half:
			return true;
	}
	return false;
}

bool known(Iridium::StructMemberInfo::Kind value) {
	switch (value) {
		case Iridium::StructMemberInfo::Kind::Value:
		case Iridium::StructMemberInfo::Kind::Struct:
		case Iridium::StructMemberInfo::Kind::Array:
		case Iridium::StructMemberInfo::Kind::Pointer:
		case Iridium::StructMemberInfo::Kind::Texture:
		case Iridium::StructMemberInfo::Kind::Sampler:
			return true;
	}
	return false;
}

bool known(Iridium::StructMemberInfo::Access value) {
	switch (value) {
		case Iridium::StructMemberInfo::Access::ReadOnly:
		case Iridium::StructMemberInfo::Access::ReadWrite:
		case Iridium::StructMemberInfo::Access::WriteOnly:
			return true;
	}
	return false;
}

bool known(Iridium::EmbeddedSampler::AddressMode value) {
	switch (value) {
		case Iridium::EmbeddedSampler::AddressMode::ClampToZero:
		case Iridium::EmbeddedSampler::AddressMode::ClampToEdge:
		case Iridium::EmbeddedSampler::AddressMode::Repeat:
		case Iridium::EmbeddedSampler::AddressMode::MirrorRepeat:
		case Iridium::EmbeddedSampler::AddressMode::ClampToBorderColor:
			return true;
	}
	return false;
}

bool known(Iridium::EmbeddedSampler::Filter value) {
	switch (value) {
		case Iridium::EmbeddedSampler::Filter::Nearest:
		case Iridium::EmbeddedSampler::Filter::Linear:
			return true;
	}
	return false;
}

bool known(Iridium::EmbeddedSampler::MipFilter value) {
	switch (value) {
		case Iridium::EmbeddedSampler::MipFilter::None:
		case Iridium::EmbeddedSampler::MipFilter::Nearest:
		case Iridium::EmbeddedSampler::MipFilter::Linear:
			return true;
	}
	return false;
}

bool known(Iridium::EmbeddedSampler::CompareFunction value) {
	switch (value) {
		case Iridium::EmbeddedSampler::CompareFunction::None:
		case Iridium::EmbeddedSampler::CompareFunction::Less:
		case Iridium::EmbeddedSampler::CompareFunction::LessEqual:
		case Iridium::EmbeddedSampler::CompareFunction::Greater:
		case Iridium::EmbeddedSampler::CompareFunction::GreaterEqual:
		case Iridium::EmbeddedSampler::CompareFunction::Equal:
		case Iridium::EmbeddedSampler::CompareFunction::NotEqual:
		case Iridium::EmbeddedSampler::CompareFunction::Always:
		case Iridium::EmbeddedSampler::CompareFunction::Never:
			return true;
	}
	return false;
}

bool known(Iridium::EmbeddedSampler::BorderColor value) {
	switch (value) {
		case Iridium::EmbeddedSampler::BorderColor::TransparentBlack:
		case Iridium::EmbeddedSampler::BorderColor::OpaqueBlack:
		case Iridium::EmbeddedSampler::BorderColor::OpaqueWhite:
			return true;
	}
	return false;
}
#pragma GCC diagnostic pop

class Writer {
public:
	std::vector<uint8_t> bytes;

	void u8(uint8_t value) { bytes.push_back(value); };
	void u32(uint32_t value) {
		uint8_t buffer[4];
		put32(buffer, value);
		bytes.insert(bytes.end(), buffer, buffer + 4);
	};
	void u64(uint64_t value) {
		uint8_t buffer[8];
		put64(buffer, value);
		bytes.insert(bytes.end(), buffer, buffer + 8);
	};
	void f32(float value) { uint32_t bits; memcpy(&bits, &value, 4); u32(bits); };
	void boolean(bool value) { u8(value ? 1 : 0); };
	void string(const std::string& value) {
		u32(static_cast<uint32_t>(value.size()));
		bytes.insert(bytes.end(), value.begin(), value.end());
	};
	template<class E>
	void enumerator(E value) { u8(static_cast<uint8_t>(value)); };
};

class Reader {
public:
	Reader(const uint8_t* begin, const uint8_t* end): _position(begin), _end(end) {};

	bool ok() const { return _ok; };
	bool atEnd() const { return _position == _end; };
	void invalidate() { _ok = false; };

	uint8_t u8() { return take(1) ? *(_position - 1) : 0; };
	uint32_t u32() { return take(4) ? get32(_position - 4) : 0; };
	uint64_t u64() { return take(8) ? get64(_position - 8) : 0; };
	float f32() { uint32_t bits = u32(); float value; memcpy(&value, &bits, 4); return value; };
	bool boolean() { uint8_t value = u8(); _ok = _ok && value <= 1; return value == 1; };
	size_t size() {
		uint64_t value = u64();
		_ok = _ok && value <= std::numeric_limits<size_t>::max();
		return _ok ? static_cast<size_t>(value) : 0;
	};
	// The next `length` bytes, or nullptr if there are fewer left
	const uint8_t* raw(size_t length) { return take(length) ? _position - length : nullptr; };
	std::string string() {
		uint32_t length = u32();
		if (!take(length)) {
			return "";
		}
		return std::string(reinterpret_cast<const char*>(_position - length), length);
	};
	// An element count, which cannot be more than what is left if each element takes `minimumBytes`
	// (this keeps a corrupt count from allocating more than the file holds).
	size_t count(size_t minimumBytes) {
		uint32_t value = u32();
		if (_ok && static_cast<uint64_t>(value) * minimumBytes > static_cast<uint64_t>(_end - _position)) {
			_ok = false;
		}
		return _ok ? value : 0;
	};
	void reject() { _ok = false; };
	template<class E>
	E enumerator() {
		auto value = static_cast<E>(u8());
		_ok = _ok && known(value);
		return value;
	};

private:
	const uint8_t* _position;
	const uint8_t* _end;
	bool _ok = true;

	bool take(size_t length) {
		if (!_ok || static_cast<size_t>(_end - _position) < length) {
			_ok = false;
			return false;
		}
		_position += length;
		return true;
	};
};

// The members are bound by name so that a field added to a struct stops this from compiling (a
// structured binding must name every member), instead of leaving the field out of the record.

void write(Writer& out, const Iridium::FunctionConstantInfo& value) {
	const auto& [name, type, index, specializationID, definedSpecializationID, componentSpecializationIDs, required] = value;
	out.string(name);
	out.enumerator(type);
	out.u64(index);
	out.u32(specializationID);
	out.u32(definedSpecializationID);
	out.u32(static_cast<uint32_t>(componentSpecializationIDs.size()));
	for (auto id: componentSpecializationIDs) {
		out.u32(id);
	}
	out.boolean(required);
}

void write(Writer& out, const Iridium::BindingInfo& value) {
	const auto& [type, index, internalIndex, textureAccessType, embeddedSamplerIndex, texelBuffer, arraySize, pixelSampled, arrayLength] = value;
	out.enumerator(type);
	out.u64(index);
	out.u64(internalIndex);
	out.enumerator(textureAccessType);
	out.u64(embeddedSamplerIndex);
	out.boolean(texelBuffer);
	out.u32(arraySize);
	out.boolean(pixelSampled);
	out.u32(arrayLength);
}

void write(Writer& out, const Iridium::EmbeddedSampler& value) {
	const auto& [widthAddressMode, heightAddressMode, depthAddressMode, magnificationFilter, minificationFilter, mipmapFilter,
		usesNormalizedCoordinates, compareFunction, anisotropyLevel, borderColor, lodMin, lodMax] = value;
	out.enumerator(widthAddressMode);
	out.enumerator(heightAddressMode);
	out.enumerator(depthAddressMode);
	out.enumerator(magnificationFilter);
	out.enumerator(minificationFilter);
	out.enumerator(mipmapFilter);
	out.boolean(usesNormalizedCoordinates);
	out.enumerator(compareFunction);
	out.u8(anisotropyLevel);
	out.enumerator(borderColor);
	out.f32(lodMin);
	out.f32(lodMax);
}

void write(Writer& out, const Iridium::StructMemberInfo& value) {
	const auto& [offset, typeName, name, kind, size, alignment, arrayLength, stride, argumentIndex,
		argumentIndexStride, access, argumentBuffer, children] = value;
	out.u64(offset);
	out.string(typeName);
	out.string(name);
	out.enumerator(kind);
	out.u64(size);
	out.u64(alignment);
	out.u64(arrayLength);
	out.u64(stride);
	out.u64(argumentIndex);
	out.u64(argumentIndexStride);
	out.enumerator(access);
	out.boolean(argumentBuffer);
	out.u32(static_cast<uint32_t>(children.size()));
	for (const auto& child: children) {
		write(out, child);
	}
}

void write(Writer& out, const Iridium::ArgumentInfo& value) {
	const auto& [type, index, name, typeName, size, alignment, members, access, active, bufferData,
		arrayLength, threadgroupMemory] = value;
	out.enumerator(type);
	out.u64(index);
	out.string(name);
	out.string(typeName);
	out.u64(size);
	out.u64(alignment);
	out.u32(static_cast<uint32_t>(members.size()));
	for (const auto& member: members) {
		write(out, member);
	}
	out.enumerator(access);
	out.boolean(active);
	write(out, bufferData);
	out.u64(arrayLength);
	out.boolean(threadgroupMemory);
}

void write(Writer& out, const Iridium::ArgumentBufferInfo& value);

void write(Writer& out, const Iridium::ArgumentBufferMemberInfo& value) {
	const auto& [name, kind, id, arrayLength, offset, byteSize, textureAccessType, writable, nestedArgumentBuffer] = value;
	out.string(name);
	out.enumerator(kind);
	out.u64(id);
	out.u64(arrayLength);
	out.u64(offset);
	out.u64(byteSize);
	out.enumerator(textureAccessType);
	out.boolean(writable);
	out.boolean(nestedArgumentBuffer != nullptr);
	if (nestedArgumentBuffer) {
		write(out, *nestedArgumentBuffer);
	}
}

void write(Writer& out, const Iridium::ArgumentBufferInfo& value) {
	const auto& [index, name, encodedLength, alignment, members] = value;
	out.u64(index);
	out.string(name);
	out.u64(encodedLength);
	out.u64(alignment);
	out.u32(static_cast<uint32_t>(members.size()));
	for (const auto& member: members) {
		write(out, member);
	}
}

void write(Writer& out, const Iridium::FunctionInfo::StageInterfaceField& value) {
	const auto& [name, type, location, perPrimitive] = value;
	out.string(name);
	out.string(type);
	out.u32(location);
	out.boolean(perPrimitive);
}

void write(Writer& out, const Iridium::FunctionInfo::ThreadgroupArgumentInfo& value) {
	const auto& [index, specializationID, elementSize] = value;
	out.u64(index);
	out.u32(specializationID);
	out.u64(elementSize);
}

void write(Writer& out, const Iridium::FunctionInfo::TileAttachmentInfo& value) {
	out.u64(value.attachment);
	out.u64(value.textureIndex);
	out.u64(value.offset);
	out.u64(value.size);
	out.string(value.typeName);
	out.string(value.name);
}

void write(Writer& out, const Iridium::FunctionInfo& value) {
	const auto& [type, patchTopology, patchControlPointCount, patchIDPatchLocation, instanceIDPatchLocation,
		baseInstancePatchLocation, implicitImageblock, fragmentImageblock, imageblock, tileAttachments,
		functionConstants, bindings, embeddedSamplers, arguments, argumentBuffers,
		stageInterface, threadgroupArguments, staticThreadgroupMemoryLength, maxTotalThreadsPerThreadgroup,
		maxTotalThreadgroupsPerMeshGrid, payloadMemoryLength, payloadMemoryAlignment, meshSharedMemoryLength,
		stageInRegionSpecializationIDs, gridSizeSpecializationIDs, numSamplesSpecializationID, externalFunctions,
		callsThroughAddresses, usesResourceHeap, textureFlags, readsStageInRegion] = value;
	out.enumerator(type);
	out.enumerator(patchTopology);
	out.u32(patchControlPointCount);
	for (const auto& location: { patchIDPatchLocation, instanceIDPatchLocation, baseInstancePatchLocation }) {
		out.boolean(location.has_value());
		if (location) out.u32(*location);
	}
	out.boolean(numSamplesSpecializationID.has_value());
	if (numSamplesSpecializationID) out.u32(*numSamplesSpecializationID);
	out.boolean(implicitImageblock);
	out.boolean(fragmentImageblock);
	out.boolean(imageblock.has_value());
	if (imageblock) {
		out.u32(imageblock->widthSpecializationID);
		out.u32(imageblock->heightSpecializationID);
		out.u32(imageblock->wordCountSpecializationID);
		out.u64(imageblock->sampleLength);
	}
	out.u32(static_cast<uint32_t>(tileAttachments.size()));
	for (const auto& item: tileAttachments) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(functionConstants.size()));
	for (const auto& item: functionConstants) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(bindings.size()));
	for (const auto& item: bindings) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(embeddedSamplers.size()));
	for (const auto& item: embeddedSamplers) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(arguments.size()));
	for (const auto& item: arguments) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(argumentBuffers.size()));
	for (const auto& item: argumentBuffers) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(stageInterface.size()));
	for (const auto& item: stageInterface) {
		write(out, item);
	}
	out.u32(static_cast<uint32_t>(threadgroupArguments.size()));
	for (const auto& item: threadgroupArguments) {
		write(out, item);
	}
	out.u64(staticThreadgroupMemoryLength);
	out.u64(maxTotalThreadsPerThreadgroup);
	out.u64(maxTotalThreadgroupsPerMeshGrid);
	out.u64(payloadMemoryLength);
	out.u64(payloadMemoryAlignment);
	out.u64(meshSharedMemoryLength);
	out.boolean(readsStageInRegion);
	out.boolean(stageInRegionSpecializationIDs.has_value());
	if (stageInRegionSpecializationIDs) {
		for (auto id: *stageInRegionSpecializationIDs) {
			out.u32(id);
		}
	}
	out.boolean(gridSizeSpecializationIDs.has_value());
	if (gridSizeSpecializationIDs) {
		for (auto id: *gridSizeSpecializationIDs) {
			out.u32(id);
		}
	}
	out.u32(static_cast<uint32_t>(externalFunctions.size()));
	for (const auto& name: externalFunctions) {
		out.string(name);
	}
	out.boolean(callsThroughAddresses);
	out.boolean(usesResourceHeap);
	out.boolean(textureFlags.has_value());
	if (textureFlags) {
		const auto& [pushConstantOffset, pushConstantSize, nullMaskOffset, srgbWriteMaskOffset] = *textureFlags;
		out.u32(pushConstantOffset);
		out.u32(pushConstantSize);
		out.u32(nullMaskOffset);
		out.u32(srgbWriteMaskOffset);
	}
}

void write(Writer& out, const Iridium::OutputInfo& value) {
	const auto& [functionInfos] = value;
	// sorted, so that one translation always gives the same bytes
	std::vector<const std::pair<const std::string, Iridium::FunctionInfo>*> sorted;
	for (const auto& entry: functionInfos) {
		sorted.push_back(&entry);
	}
	std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
	out.u32(static_cast<uint32_t>(sorted.size()));
	for (const auto* entry: sorted) {
		out.string(entry->first);
		write(out, entry->second);
	}
}

// The smallest a serialized element can be, for Reader::count
constexpr size_t minFunctionConstantBytes = 4 + 1 + 8 + 4 + 4 + 4 + 1;
constexpr size_t minBindingBytes = 1 + 8 + 8 + 1 + 8 + 1;
constexpr size_t minEmbeddedSamplerBytes = 3 + 2 + 1 + 1 + 1 + 1 + 1 + 4 + 4;
constexpr size_t minMemberBytes = 8 + 4 + 4 + 1 + 6 * 8 + 1 + 1 + 4;
constexpr size_t minStageInterfaceFieldBytes = 4 + 4 + 4 + 1;
constexpr size_t minArgumentBytes = 1 + 8 + 4 + 4 + 8 + 8 + 4 + 2 + minMemberBytes + 8 + 1;
constexpr size_t minArgumentBufferMemberBytes = 4 + 1 + 4 * 8 + 1 + 1 + 1;
constexpr size_t minArgumentBufferBytes = 8 + 4 + 8 + 8 + 4;
constexpr size_t minThreadgroupArgumentBytes = 8 + 4 + 8;
constexpr size_t minFunctionBytes = 2 + 4 + 6 + 8 * 4 + 6 * 8 + 3 + 4 + 3;

void read(Reader& in, Iridium::FunctionConstantInfo& value) {
	value.name = in.string();
	value.type = in.enumerator<Iridium::FunctionConstantInfo::Type>();
	value.index = in.size();
	value.specializationID = in.u32();
	value.definedSpecializationID = in.u32();
	value.componentSpecializationIDs.resize(in.count(4));
	for (auto& id: value.componentSpecializationIDs) {
		id = in.u32();
	}
	value.required = in.boolean();
}

void read(Reader& in, Iridium::BindingInfo& value) {
	value.type = in.enumerator<Iridium::BindingType>();
	value.index = in.size();
	value.internalIndex = in.size();
	value.textureAccessType = in.enumerator<Iridium::TextureAccessType>();
	value.embeddedSamplerIndex = in.size();
	value.texelBuffer = in.boolean();
	value.arraySize = in.u32();
	value.pixelSampled = in.boolean();
	value.arrayLength = in.u32();
}

void read(Reader& in, Iridium::EmbeddedSampler& value) {
	using S = Iridium::EmbeddedSampler;
	value.widthAddressMode = in.enumerator<S::AddressMode>();
	value.heightAddressMode = in.enumerator<S::AddressMode>();
	value.depthAddressMode = in.enumerator<S::AddressMode>();
	value.magnificationFilter = in.enumerator<S::Filter>();
	value.minificationFilter = in.enumerator<S::Filter>();
	value.mipmapFilter = in.enumerator<S::MipFilter>();
	value.usesNormalizedCoordinates = in.boolean();
	value.compareFunction = in.enumerator<S::CompareFunction>();
	value.anisotropyLevel = in.u8();
	value.borderColor = in.enumerator<S::BorderColor>();
	value.lodMin = in.f32();
	value.lodMax = in.f32();
}

void read(Reader& in, Iridium::StructMemberInfo& value, unsigned depth = 0) {
	if (depth == 64) {
		in.reject();
		return;
	}
	value.offset = in.size();
	value.typeName = in.string();
	value.name = in.string();
	value.kind = in.enumerator<Iridium::StructMemberInfo::Kind>();
	value.size = in.size();
	value.alignment = in.size();
	value.arrayLength = in.size();
	value.stride = in.size();
	value.argumentIndex = in.size();
	value.argumentIndexStride = in.size();
	value.access = in.enumerator<Iridium::StructMemberInfo::Access>();
	value.argumentBuffer = in.boolean();
	value.children.resize(in.count(minMemberBytes));
	for (auto& child: value.children) {
		read(in, child, depth + 1);
	}
}

void read(Reader& in, Iridium::FunctionInfo::StageInterfaceField& value) {
	value.name = in.string();
	value.type = in.string();
	value.location = in.u32();
	value.perPrimitive = in.boolean();
}

void read(Reader& in, Iridium::FunctionInfo::ThreadgroupArgumentInfo& value) {
	value.index = in.size();
	value.specializationID = in.u32();
	value.elementSize = in.size();
}

void read(Reader& in, Iridium::ArgumentInfo& value) {
	value.type = in.enumerator<Iridium::BindingType>();
	value.index = in.size();
	value.name = in.string();
	value.typeName = in.string();
	value.size = in.size();
	value.alignment = in.size();
	value.members.resize(in.count(minMemberBytes));
	for (auto& member: value.members) {
		read(in, member);
	}
	value.access = in.enumerator<Iridium::StructMemberInfo::Access>();
	value.active = in.boolean();
	read(in, value.bufferData);
	value.arrayLength = in.size();
	value.threadgroupMemory = in.boolean();
}

void read(Reader& in, Iridium::ArgumentBufferInfo& value, size_t depth);

void read(Reader& in, Iridium::ArgumentBufferMemberInfo& value, size_t depth) {
	value.name = in.string();
	value.kind = in.enumerator<Iridium::ArgumentBufferMemberKind>();
	value.id = in.size();
	value.arrayLength = in.size();
	value.offset = in.size();
	value.byteSize = in.size();
	value.textureAccessType = in.enumerator<Iridium::TextureAccessType>();
	value.writable = in.boolean();
	if (in.boolean()) {
		if (depth == 16) {
			in.reject();
			return;
		}
		value.nestedArgumentBuffer = std::make_shared<Iridium::ArgumentBufferInfo>();
		read(in, *value.nestedArgumentBuffer, depth + 1);
	}
}

void read(Reader& in, Iridium::ArgumentBufferInfo& value, size_t depth) {
	value.index = in.size();
	value.name = in.string();
	value.encodedLength = in.size();
	value.alignment = in.size();
	value.members.resize(in.count(minArgumentBufferMemberBytes));
	for (auto& member: value.members) {
		read(in, member, depth);
	}
}

template<class T>
void readList(Reader& in, std::vector<T>& list, size_t minimumBytes) {
	list.resize(in.count(minimumBytes));
	for (auto& item: list) {
		read(in, item);
	}
}

void read(Reader& in, Iridium::FunctionInfo& value) {
	value.type = in.enumerator<Iridium::FunctionType>();
	value.patchTopology = in.enumerator<Iridium::PatchTopology>();
	value.patchControlPointCount = in.u32();
	if (in.boolean()) value.patchIDPatchLocation = in.u32();
	if (in.boolean()) value.instanceIDPatchLocation = in.u32();
	if (in.boolean()) value.baseInstancePatchLocation = in.u32();
	if (in.boolean()) value.numSamplesSpecializationID = in.u32();
	value.implicitImageblock = in.boolean();
	value.fragmentImageblock = in.boolean();
	if (in.boolean()) {
		Iridium::FunctionInfo::ImageblockInfo imageblock;
		imageblock.widthSpecializationID = in.u32();
		imageblock.heightSpecializationID = in.u32();
		imageblock.wordCountSpecializationID = in.u32();
		imageblock.sampleLength = in.size();
		value.imageblock = imageblock;
	}
	value.tileAttachments.resize(in.count(40));
	for (auto& attachment: value.tileAttachments) {
		attachment.attachment = in.size();
		attachment.textureIndex = in.size();
		attachment.offset = in.size();
		attachment.size = in.size();
		attachment.typeName = in.string();
		attachment.name = in.string();
	}
	readList(in, value.functionConstants, minFunctionConstantBytes);
	readList(in, value.bindings, minBindingBytes);
	readList(in, value.embeddedSamplers, minEmbeddedSamplerBytes);
	readList(in, value.arguments, minArgumentBytes);
	value.argumentBuffers.resize(in.count(minArgumentBufferBytes));
	for (auto& argumentBuffer: value.argumentBuffers) {
		read(in, argumentBuffer, 0);
	}
	readList(in, value.stageInterface, minStageInterfaceFieldBytes);
	readList(in, value.threadgroupArguments, minThreadgroupArgumentBytes);
	value.staticThreadgroupMemoryLength = in.size();
	value.maxTotalThreadsPerThreadgroup = in.size();
	value.maxTotalThreadgroupsPerMeshGrid = in.size();
	value.payloadMemoryLength = in.size();
	value.payloadMemoryAlignment = in.size();
	value.meshSharedMemoryLength = in.size();
	value.readsStageInRegion = in.boolean();
	if (in.boolean()) {
		std::array<uint32_t, 6> ids;
		for (auto& id: ids) {
			id = in.u32();
		}
		value.stageInRegionSpecializationIDs = ids;
	}
	if (in.boolean()) {
		std::array<uint32_t, 3> ids;
		for (auto& id: ids) {
			id = in.u32();
		}
		value.gridSizeSpecializationIDs = ids;
	}
	value.externalFunctions.resize(in.count(4));
	for (auto& name: value.externalFunctions) {
		name = in.string();
	}
	value.callsThroughAddresses = in.boolean();
	value.usesResourceHeap = in.boolean();
	if (in.boolean()) {
		Iridium::FunctionInfo::TextureFlags flags;
		flags.pushConstantOffset = in.u32();
		flags.pushConstantSize = in.u32();
		flags.nullMaskOffset = in.u32();
		flags.srgbWriteMaskOffset = in.u32();
		value.textureFlags = flags;
	}
}

void read(Reader& in, Iridium::OutputInfo& value) {
	size_t functions = in.count(4 + minFunctionBytes);
	for (size_t i = 0; i < functions && in.ok(); ++i) {
		auto name = in.string();
		Iridium::FunctionInfo info;
		read(in, info);
		value.functionInfos.emplace(std::move(name), std::move(info));
	}
}

}

std::vector<uint8_t> Indium::TranslationRecord::encode(const Sha256Digest& key, const TranslationCache::Entry& entry, uint64_t translateNanos) {
	Writer payload;
	payload.u64(translateNanos);
	payload.u64(entry.spirv.size());
	payload.bytes.insert(payload.bytes.end(), entry.spirv.begin(), entry.spirv.end());
	write(payload, entry.outputInfo);

	std::vector<uint8_t> out(headerSize);
	memcpy(&out[0], magic, 8);
	put32(&out[8], layoutVersion);
	put32(&out[12], headerSize);
	memcpy(&out[16], key.data(), key.size());
	put64(&out[48], payload.bytes.size());
	auto digest = Sha256::of(payload.bytes.data(), payload.bytes.size());
	memcpy(&out[56], digest.data(), digest.size());
	out.insert(out.end(), payload.bytes.begin(), payload.bytes.end());
	return out;
};

bool Indium::TranslationRecord::decode(const Sha256Digest& key, const uint8_t* bytes, size_t size, TranslationCache::Entry& entry, uint64_t& translateNanos) {
	if (size < headerSize || memcmp(bytes, magic, 8) != 0 || get32(bytes + 8) != layoutVersion || get32(bytes + 12) != headerSize) {
		return false;
	}
	if (memcmp(bytes + 16, key.data(), key.size()) != 0 || get64(bytes + 48) != size - headerSize) {
		return false;
	}
	const uint8_t* payload = bytes + headerSize;
	size_t payloadSize = size - headerSize;
	auto digest = Sha256::of(payload, payloadSize);
	if (memcmp(digest.data(), bytes + 56, digest.size()) != 0) {
		return false;
	}

	Reader in(payload, payload + payloadSize);
	uint64_t nanos = in.u64();
	size_t spirvSize = in.size();
	if (!in.ok() || spirvSize > payloadSize || spirvSize < 5 * sizeof(uint32_t) || spirvSize % sizeof(uint32_t) != 0) {
		return false;
	}
	TranslationCache::Entry decoded;
	auto module = in.raw(spirvSize);
	if (!module || get32(module) != 0x07230203) {
		return false;
	}
	decoded.spirv.assign(module, module + spirvSize);
	read(in, decoded.outputInfo);
	if (!in.ok() || !in.atEnd()) {
		return false;
	}

	entry = std::move(decoded);
	translateNanos = nanos;
	return true;
};
