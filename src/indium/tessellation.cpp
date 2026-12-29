// Copyright (C) 2026 Lubos Dolezel
#include <type_traits>
#include <indium/tessellation.private.hpp>

#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/spirv-scan.private.hpp>
#include <iridium/spirv.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace {
	using Builder = Iridium::SPIRV::Builder;
	using Id = Iridium::SPIRV::ResultID;
	using Opcode = Iridium::SPIRV::Opcode;
	using Storage = Iridium::SPIRV::StorageClass;
	using Type = Iridium::SPIRV::Type;

	struct SourceType {
		uint16_t opcode = 0;
		std::vector<uint32_t> operands;
	};

	struct InterfaceValue {
		uint32_t location = 0;
		uint32_t sourceType = 0;
		bool patch = false;
	};

	struct ModuleInterface {
		std::unordered_map<uint32_t, SourceType> types;
		std::unordered_map<uint32_t, uint64_t> constants;
		std::vector<InterfaceValue> values;
	};

	ModuleInterface readInterface(const std::vector<uint32_t>& words, const std::string& entry,
		const Indium::FunctionInfo& info) {
		ModuleInterface result;
		std::unordered_map<uint32_t, uint32_t> pointerTargets;
		std::unordered_map<uint32_t, uint32_t> variableTypes;
		std::unordered_map<uint32_t, uint32_t> locations;
		std::unordered_set<uint32_t> patches;
		std::unordered_set<uint32_t> builtins;
		std::unordered_set<uint32_t> entryInterface;

		for (size_t at = 5; at < words.size();) {
			const uint32_t count = words[at] >> 16;
			const uint16_t opcode = words[at] & 0xffff;
			if (count == 0 || at + count > words.size()) {
				throw std::runtime_error("The tessellation evaluation module is malformed");
			}
			if (opcode >= 19 && opcode <= 33 && count >= 2) {
				result.types[words[at + 1]] = SourceType { opcode,
					std::vector<uint32_t>(words.begin() + at + 2, words.begin() + at + count) };
				if (opcode == 32 && count == 4) pointerTargets[words[at + 1]] = words[at + 3];
			} else if (opcode == 43 && count >= 4) {
				uint64_t value = words[at + 3];
				if (count >= 5) value |= uint64_t(words[at + 4]) << 32;
				result.constants[words[at + 2]] = value;
			} else if (opcode == 59 && count >= 4 && words[at + 3] == 1) {
				variableTypes[words[at + 2]] = words[at + 1];
			} else if (opcode == 71 && count >= 3) {
				if (words[at + 2] == 30 && count == 4) locations[words[at + 1]] = words[at + 3];
				if (words[at + 2] == 15) patches.insert(words[at + 1]);
				if (words[at + 2] == 11) builtins.insert(words[at + 1]);
			} else if (opcode == 15 && count >= 4 && words[at + 1] == 2) {
				std::string name;
				size_t nameEnd = 0;
				if (Indium::readSpirvLiteralString(words, at + 3, at + count, name, nameEnd) && name == entry) {
					entryInterface.insert(words.begin() + nameEnd, words.begin() + at + count);
				}
			}
			at += count;
		}

		for (uint32_t variable: entryInterface) {
			auto variableType = variableTypes.find(variable);
			auto location = locations.find(variable);
			if (variableType == variableTypes.end() || location == locations.end() || builtins.count(variable)) continue;
			auto target = pointerTargets.find(variableType->second);
			if (target == pointerTargets.end()) throw std::runtime_error("A tessellation input has no pointee type");
			result.values.push_back({ location->second, target->second, patches.count(variable) != 0 });
		}
		std::sort(result.values.begin(), result.values.end(), [](const auto& a, const auto& b) {
			return a.location < b.location;
		});
		if (result.values.empty() && (info.patchIDPatchLocation
			|| info.instanceIDPatchLocation || info.baseInstancePatchLocation)) {
			throw std::runtime_error("The post-tessellation function has no readable patch interface");
		}
		return result;
	}

	class TypeImporter {
	public:
		TypeImporter(Builder& builder, const ModuleInterface& source): _builder(builder), _source(source) {}

		Id get(uint32_t sourceID) {
			if (auto found = _imported.find(sourceID); found != _imported.end()) return found->second;
			auto found = _source.types.find(sourceID);
			if (found == _source.types.end()) throw std::runtime_error("A tessellation interface names an unknown type");
			const auto& source = found->second;
			Id result = 0;
			switch (source.opcode) {
				case 20:
					result = _builder.declareType(Type(Type::BooleanTag {}));
					break;
				case 21:
					if (source.operands.size() != 2) throw std::runtime_error("Malformed integer interface type");
					result = _builder.declareType(Type(Type::IntegerTag {}, source.operands[0], source.operands[1] != 0));
					break;
				case 22:
					if (source.operands.size() != 1) throw std::runtime_error("Malformed floating interface type");
					result = _builder.declareType(Type(Type::FloatTag {}, source.operands[0]));
					break;
				case 23:
					if (source.operands.size() != 2) throw std::runtime_error("Malformed vector interface type");
					result = _builder.declareType(Type(Type::VectorTag {}, source.operands[1], get(source.operands[0])));
					break;
				case 28: {
					if (source.operands.size() != 2) throw std::runtime_error("Malformed array interface type");
					auto length = _source.constants.find(source.operands[1]);
					if (length == _source.constants.end() || length->second > UINT32_MAX) throw std::runtime_error("A tessellation interface array has no fixed length");
					const Id element = get(source.operands[0]);
					const auto elementInfo = *_builder.reverseLookupType(element);
					Type array(Type::ArrayTag {}, element, length->second, elementInfo.size * length->second, elementInfo.alignment);
					array.layoutFree = true;
					result = _builder.declareType(array);
					break;
				}
				case 30: {
					std::vector<Type::Member> members;
					size_t offset = 0, alignment = 1;
					for (uint32_t memberSource: source.operands) {
						const Id member = get(memberSource);
						const auto memberInfo = *_builder.reverseLookupType(member);
						offset = (offset + memberInfo.alignment - 1) & ~(memberInfo.alignment - 1);
						members.push_back({ member, offset, {} });
						offset += memberInfo.size;
						alignment = std::max(alignment, memberInfo.alignment);
					}
					offset = (offset + alignment - 1) & ~(alignment - 1);
					Type structure(Type::StructureTag {}, std::move(members), offset, alignment);
					structure.layoutFree = true;
					result = _builder.declareType(structure);
					break;
				}
				default:
					throw std::runtime_error("A tessellation interface uses a type the generated stages cannot carry");
			}
			_imported[sourceID] = result;
			return result;
		}

		uint32_t arrayElementSource(uint32_t sourceID) const {
			auto found = _source.types.find(sourceID);
			if (found == _source.types.end() || found->second.opcode != 28 || found->second.operands.size() != 2) {
				throw std::runtime_error("A control-point input is not an array");
			}
			return found->second.operands[0];
		}

		const SourceType& sourceType(uint32_t sourceID) const { return _source.types.at(sourceID); }

	private:
		Builder& _builder;
		const ModuleInterface& _source;
		std::unordered_map<uint32_t, Id> _imported;
	};

	Id pointer(Builder& builder, Storage storage, Id type) {
		return builder.declareType(Type(Type::PointerTag {}, storage, type, 8));
	}

	Id variable(Builder& builder, Storage storage, Id type, uint32_t location, bool patch = false) {
		const Id result = builder.addGlobalVariable(pointer(builder, storage, type), storage);
		builder.addDecoration(result, { Iridium::SPIRV::DecorationType::Location, { location } });
		if (patch) builder.addDecoration(result, { Iridium::SPIRV::DecorationType::Patch, {} });
		return result;
	}

	Id builtin(Builder& builder, Storage storage, Id type, Iridium::SPIRV::BuiltinID name, bool patch = false) {
		const Id result = builder.addGlobalVariable(pointer(builder, storage, type), storage);
		builder.addDecoration(result, { Iridium::SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(name) } });
		if (patch) builder.addDecoration(result, { Iridium::SPIRV::DecorationType::Patch, {} });
		return result;
	}

	struct CommonTypes {
		Id voidType;
		Id boolType;
		Id uintType;
		Id intType;
		Id ulongType;
		Id floatType;
		Id vec2Type;
		Id vec4Type;
		Id functionType;
	};

	CommonTypes commonTypes(Builder& builder) {
		CommonTypes t;
		t.voidType = builder.declareType(Type(Type::VoidTag {}));
		t.boolType = builder.declareType(Type(Type::BooleanTag {}));
		t.uintType = builder.declareType(Type(Type::IntegerTag {}, 32, false));
		t.intType = builder.declareType(Type(Type::IntegerTag {}, 32, true));
		t.ulongType = builder.declareType(Type(Type::IntegerTag {}, 64, false));
		t.floatType = builder.declareType(Type(Type::FloatTag {}, 32));
		t.vec2Type = builder.declareType(Type(Type::VectorTag {}, 2, t.floatType));
		t.vec4Type = builder.declareType(Type(Type::VectorTag {}, 4, t.floatType));
		t.functionType = builder.declareType(Type(Type::FunctionTag {}, t.voidType, {}, 8));
		return t;
	}

	struct PushConstants {
		Id variable;
		Id ulongPointer;
	};

	PushConstants pushConstants(Builder& builder, const CommonTypes& types) {
		Type block(Type::StructureTag {}, { Type::Member { types.ulongType, Indium::tessellationDrawAddressOffset, {} } },
			Indium::tessellationDrawAddressOffset + sizeof(uint64_t), alignof(uint64_t));
		const Id blockType = builder.declareType(block);
		builder.addDecoration(blockType, { Iridium::SPIRV::DecorationType::Block, {} });
		const Id result = builder.addGlobalVariable(pointer(builder, Storage::PushConstant, blockType), Storage::PushConstant);
		return { result, pointer(builder, Storage::PushConstant, types.ulongType) };
	}

	Id metadataAddress(Builder& builder, const CommonTypes& types, const PushConstants& push) {
		const Id zero = builder.declareConstantScalar<uint32_t>(0);
		return builder.encodeLoad(types.ulongType, builder.encodeAccessChain(push.ulongPointer, push.variable, { zero }));
	}

	Id addAddress(Builder& builder, const CommonTypes& types, Id address, uint64_t offset) {
		return builder.encodeArithBinop(Opcode::IAdd, types.ulongType, address,
			builder.declareConstantScalar<uint64_t>(offset));
	}

	Id loadAt(Builder& builder, const CommonTypes& types, Id base, Id byteOffset, Id type, uint8_t alignment = 1) {
		const Id address = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, base, byteOffset);
		const Id physicalPointer = pointer(builder, Storage::PhysicalStorageBuffer, type);
		return builder.encodeLoad(type, builder.encodeConvertUToPtr(physicalPointer, address), alignment);
	}

	// a constant offset, of any integer type but the one an ID has: offsetof() is neither that nor uint64_t everywhere
	template<typename Offset, typename = std::enable_if_t<!std::is_same_v<Offset, Id>>>
	Id loadAt(Builder& builder, const CommonTypes& types, Id base, Offset offset, Id type, uint8_t alignment = 1) {
		return loadAt(builder, types, base, builder.declareConstantScalar<uint64_t>(static_cast<uint64_t>(offset)), type, alignment);
	}

	Id toUlong(Builder& builder, const CommonTypes& types, Id value) {
		return builder.encodeUConvert(types.ulongType, value);
	}

	Id optionalIndex(Builder& builder, const CommonTypes& types, Id address, Id length, Id fallback,
		Indium::TessellationControlPointIndexType indexType = Indium::TessellationControlPointIndexType::UInt32) {
		const Id zero64 = builder.declareConstantScalar<uint64_t>(0);
		const Id present = builder.encodeOp(Opcode::INotEqual, types.boolType, { address, zero64 });
		const Id presentBlock = builder.reserveResultID();
		const Id loadBlock = builder.reserveResultID();
		const Id pastBlock = builder.reserveResultID();
		const Id presentMergeBlock = builder.reserveResultID();
		const Id fallbackBlock = builder.reserveResultID();
		const Id mergeBlock = builder.reserveResultID();
		builder.encodeSelectionMerge(mergeBlock);
		builder.encodeBranchConditional(present, presentBlock, fallbackBlock);
		builder.insertLabel(presentBlock);
		const uint64_t indexSize = indexType == Indium::TessellationControlPointIndexType::UInt16 ? 2 : 4;
		const Id byteOffset = builder.encodeArithBinop(Opcode::IMul, types.ulongType, toUlong(builder, types, fallback),
			builder.declareConstantScalar<uint64_t>(indexSize));
		const Id end = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, byteOffset,
			builder.declareConstantScalar<uint64_t>(indexSize));
		const Id inBounds = builder.encodeOp(Opcode::ULessThanEqual, types.boolType,
			{ end, length });
		builder.encodeSelectionMerge(presentMergeBlock);
		builder.encodeBranchConditional(inBounds, loadBlock, pastBlock);
		builder.insertLabel(loadBlock);
		Id loaded = 0;
		if (indexType == Indium::TessellationControlPointIndexType::UInt16) {
			const Id word = loadAt(builder, types, address, byteOffset, types.uintType);
			loaded = builder.encodeOp(Opcode::BitFieldUExtract, types.uintType, { word,
				builder.declareConstantScalar<uint32_t>(0), builder.declareConstantScalar<uint32_t>(16) });
		} else {
			loaded = loadAt(builder, types, address, byteOffset, types.uintType);
		}
		builder.encodeBranch(presentMergeBlock);
		builder.insertLabel(pastBlock);
		builder.encodeBranch(presentMergeBlock);
		builder.insertLabel(presentMergeBlock);
		const Id presentValue = builder.encodePhi(types.uintType, { { loaded, loadBlock },
			{ builder.declareConstantScalar<uint32_t>(0), pastBlock } });
		builder.encodeBranch(mergeBlock);
		builder.insertLabel(fallbackBlock);
		builder.encodeBranch(mergeBlock);
		builder.insertLabel(mergeBlock);
		return builder.encodePhi(types.uintType, { { presentValue, presentMergeBlock }, { fallback, fallbackBlock } });
	}

	struct FormatInfo {
		enum class Kind { Float, Half, UInt, SInt, UNorm, SNorm, PackedUNorm, PackedSNorm } kind;
		uint32_t components;
		uint32_t bits;
		bool bgra = false;
	};

	FormatInfo formatInfo(Indium::VertexFormat format) {
		using F = Indium::VertexFormat;
		auto vector = [&](FormatInfo::Kind kind, uint32_t bits, uint32_t first, uint32_t last) -> FormatInfo {
			return { kind, static_cast<uint32_t>(format) - first + 2, bits, false };
		};
		const uint32_t value = static_cast<uint32_t>(format);
		if (format >= F::UChar2 && format <= F::UChar4) return vector(FormatInfo::Kind::UInt, 8, static_cast<uint32_t>(F::UChar2), static_cast<uint32_t>(F::UChar4));
		if (format >= F::Char2 && format <= F::Char4) return vector(FormatInfo::Kind::SInt, 8, static_cast<uint32_t>(F::Char2), static_cast<uint32_t>(F::Char4));
		if (format >= F::UChar2Normalized && format <= F::UChar4Normalized) return vector(FormatInfo::Kind::UNorm, 8, static_cast<uint32_t>(F::UChar2Normalized), static_cast<uint32_t>(F::UChar4Normalized));
		if (format >= F::Char2Normalized && format <= F::Char4Normalized) return vector(FormatInfo::Kind::SNorm, 8, static_cast<uint32_t>(F::Char2Normalized), static_cast<uint32_t>(F::Char4Normalized));
		if (format >= F::UShort2 && format <= F::UShort4) return vector(FormatInfo::Kind::UInt, 16, static_cast<uint32_t>(F::UShort2), static_cast<uint32_t>(F::UShort4));
		if (format >= F::Short2 && format <= F::Short4) return vector(FormatInfo::Kind::SInt, 16, static_cast<uint32_t>(F::Short2), static_cast<uint32_t>(F::Short4));
		if (format >= F::UShort2Normalized && format <= F::UShort4Normalized) return vector(FormatInfo::Kind::UNorm, 16, static_cast<uint32_t>(F::UShort2Normalized), static_cast<uint32_t>(F::UShort4Normalized));
		if (format >= F::Short2Normalized && format <= F::Short4Normalized) return vector(FormatInfo::Kind::SNorm, 16, static_cast<uint32_t>(F::Short2Normalized), static_cast<uint32_t>(F::Short4Normalized));
		if (format >= F::Half2 && format <= F::Half4) return vector(FormatInfo::Kind::Half, 16, static_cast<uint32_t>(F::Half2), static_cast<uint32_t>(F::Half4));
		if (format >= F::Float && format <= F::Float4) return { FormatInfo::Kind::Float, value - static_cast<uint32_t>(F::Float) + 1, 32, false };
		if (format >= F::Int && format <= F::Int4) return { FormatInfo::Kind::SInt, value - static_cast<uint32_t>(F::Int) + 1, 32, false };
		if (format >= F::UInt && format <= F::UInt4) return { FormatInfo::Kind::UInt, value - static_cast<uint32_t>(F::UInt) + 1, 32, false };
		switch (format) {
			case F::UChar: return { FormatInfo::Kind::UInt, 1, 8, false };
			case F::Char: return { FormatInfo::Kind::SInt, 1, 8, false };
			case F::UCharNormalized: return { FormatInfo::Kind::UNorm, 1, 8, false };
			case F::CharNormalized: return { FormatInfo::Kind::SNorm, 1, 8, false };
			case F::UShort: return { FormatInfo::Kind::UInt, 1, 16, false };
			case F::Short: return { FormatInfo::Kind::SInt, 1, 16, false };
			case F::UShortNormalized: return { FormatInfo::Kind::UNorm, 1, 16, false };
			case F::ShortNormalized: return { FormatInfo::Kind::SNorm, 1, 16, false };
			case F::Half: return { FormatInfo::Kind::Half, 1, 16, false };
			case F::UChar4Normalized_BGRA: return { FormatInfo::Kind::UNorm, 4, 8, true };
			case F::UInt1010102Normalized: return { FormatInfo::Kind::PackedUNorm, 4, 10, false };
			case F::Int1010102Normalized: return { FormatInfo::Kind::PackedSNorm, 4, 10, false };
			default: throw std::runtime_error("A tessellation vertex attribute uses an unsupported format");
		}
	}

	Id construct(Builder& builder, Id type, const std::vector<Id>& members) {
		return builder.encodeOp(Opcode::CompositeConstruct, type, members);
	}

	Id fetchAttribute(Builder& builder, const CommonTypes& types, Id metadata, Id vertexIndex, Id instanceIndex,
		uint32_t controlPoints, const Indium::VertexDescriptor& descriptor, uint32_t location,
		Id targetType, Indium::TessellationControlPointIndexType controlIndexType) {
		auto attribute = descriptor.attributes.find(location);
		if (attribute == descriptor.attributes.end() || attribute->second.format == Indium::VertexFormat::Invalid) {
			throw std::runtime_error("A tessellation input has no vertex descriptor attribute at location " + std::to_string(location));
		}
		auto layout = descriptor.layouts.find(attribute->second.bufferIndex);
		if (layout == descriptor.layouts.end() || attribute->second.bufferIndex >= 31) {
			throw std::runtime_error("A tessellation attribute uses a vertex buffer without a supported layout");
		}
		const auto& layoutInfo = layout->second;
		if (layoutInfo.stepRate == 0 || layoutInfo.stride == Indium::vertexStrideDynamic) {
			throw std::runtime_error("Tessellation does not support a zero or dynamic vertex step rate");
		}
		const Id patch = builder.encodeArithBinop(Opcode::UDiv, types.uintType, vertexIndex,
			builder.declareConstantScalar<uint32_t>(controlPoints));
		const Id control = builder.encodeArithBinop(Opcode::UMod, types.uintType, vertexIndex,
			builder.declareConstantScalar<uint32_t>(controlPoints));
		Id index = 0;
		switch (layoutInfo.stepFunction) {
			case Indium::VertexStepFunction::Constant:
				index = builder.declareConstantScalar<uint32_t>(0);
				break;
			case Indium::VertexStepFunction::PerPatchControlPoint: {
				const Id linear = builder.encodeArithBinop(Opcode::IAdd, types.uintType,
					builder.encodeArithBinop(Opcode::IMul, types.uintType, patch,
						builder.declareConstantScalar<uint32_t>(controlPoints)), control);
				const Id address = loadAt(builder, types, metadata,
					offsetof(Indium::TessellationDrawMetadata, controlPointIndexAddress), types.ulongType, 8);
				const Id length = loadAt(builder, types, metadata,
					offsetof(Indium::TessellationDrawMetadata, controlPointIndexLength), types.ulongType, 8);
				index = optionalIndex(builder, types, address, length, linear, controlIndexType);
				break;
			}
			case Indium::VertexStepFunction::PerPatch: {
				const Id address = loadAt(builder, types, metadata,
					offsetof(Indium::TessellationDrawMetadata, patchIndexAddress), types.ulongType, 8);
				const Id length = loadAt(builder, types, metadata,
					offsetof(Indium::TessellationDrawMetadata, patchIndexLength), types.ulongType, 8);
				index = optionalIndex(builder, types, address, length, patch);
				break;
			}
			case Indium::VertexStepFunction::PerInstance:
				index = instanceIndex;
				break;
			default:
				throw std::runtime_error("A tessellation vertex layout has an invalid step function");
		}
		if (layoutInfo.stepRate != 1) {
			index = builder.encodeArithBinop(Opcode::UDiv, types.uintType, index,
				builder.declareConstantScalar<uint32_t>(layoutInfo.stepRate));
		}

		const size_t bufferOffset = attribute->second.bufferIndex * sizeof(Indium::TessellationDrawMetadata::VertexBuffer);
		const Id bufferAddress = loadAt(builder, types, metadata, bufferOffset, types.ulongType, 8);
		const Id stride = loadAt(builder, types, metadata, bufferOffset + offsetof(Indium::TessellationDrawMetadata::VertexBuffer, stride), types.uintType, 4);
		Id byteOffset = builder.encodeArithBinop(Opcode::IMul, types.ulongType, toUlong(builder, types, index),
			toUlong(builder, types, stride));
		byteOffset = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, byteOffset,
			builder.declareConstantScalar<uint64_t>(attribute->second.offset));

		const auto target = *builder.reverseLookupType(targetType);
		const Id targetScalar = target.backingType == Type::BackingType::Vector ? target.targetType : targetType;
		const auto scalar = *builder.reverseLookupType(targetScalar);
		if ((scalar.backingType != Type::BackingType::FloatingPoint && scalar.backingType != Type::BackingType::Integer)
			|| scalar.scalarWidth != 32 || (target.backingType == Type::BackingType::Vector && target.entryCount > 4)) {
			throw std::runtime_error("A tessellation attribute has a non-32-bit scalar or vector type");
		}
		const uint32_t targetComponents = target.backingType == Type::BackingType::Vector ? target.entryCount : 1;
		const auto format = formatInfo(attribute->second.format);
		const Id bufferLength = loadAt(builder, types, metadata,
			bufferOffset + offsetof(Indium::TessellationDrawMetadata::VertexBuffer, length), types.uintType, 4);
		const uint64_t attributeSize = format.kind == FormatInfo::Kind::PackedUNorm
			|| format.kind == FormatInfo::Kind::PackedSNorm ? 4 : (format.components * format.bits + 7) / 8;
		const Id attributeEnd = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, byteOffset,
			builder.declareConstantScalar<uint64_t>(attributeSize));
		const Id inBounds = builder.encodeOp(Opcode::ULessThanEqual, types.boolType,
			{ attributeEnd, toUlong(builder, types, bufferLength) });
		const Id loadBlock = builder.reserveResultID();
		const Id fallbackBlock = builder.reserveResultID();
		const Id mergeBlock = builder.reserveResultID();
		builder.encodeSelectionMerge(mergeBlock);
		builder.encodeBranchConditional(inBounds, loadBlock, fallbackBlock);
		builder.insertLabel(loadBlock);
		std::vector<Id> components;
		for (uint32_t component = 0; component < std::min(targetComponents, format.components); ++component) {
			const uint32_t sourceComponent = format.bgra && component < 3 ? 2 - component : component;
			Id value = 0;
			Id valueType = types.floatType;
			bool valueIsFloat = true;
			if (format.kind == FormatInfo::Kind::Float) {
				const Id word = loadAt(builder, types, bufferAddress,
					builder.encodeArithBinop(Opcode::IAdd, types.ulongType, byteOffset,
						builder.declareConstantScalar<uint64_t>(sourceComponent * 4)), types.uintType);
				value = builder.encodeBitcast(types.floatType, word);
			} else if (format.kind == FormatInfo::Kind::Half) {
				const uint32_t pair = sourceComponent / 2;
				const Id word = loadAt(builder, types, bufferAddress,
					builder.encodeArithBinop(Opcode::IAdd, types.ulongType, byteOffset,
						builder.declareConstantScalar<uint64_t>(pair * 4)), types.uintType);
				const Id unpacked = builder.encodeGLSLOp(Iridium::SPIRV::GLSLOpcode::UnpackHalf2x16, types.vec2Type, { word });
				value = builder.encodeCompositeExtract(types.floatType, unpacked, { sourceComponent % 2 });
			} else {
				uint32_t width = format.bits;
				uint32_t bit = sourceComponent * width;
				Id componentOffset = byteOffset;
				if (format.kind == FormatInfo::Kind::PackedUNorm || format.kind == FormatInfo::Kind::PackedSNorm) {
					width = sourceComponent == 3 ? 2 : 10;
					bit = sourceComponent == 3 ? 30 : sourceComponent * 10;
				} else {
					componentOffset = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, byteOffset,
						builder.declareConstantScalar<uint64_t>((bit / 32) * 4));
					bit %= 32;
				}
				const Id word = loadAt(builder, types, bufferAddress, componentOffset, types.uintType);
				const bool signedValue = format.kind == FormatInfo::Kind::SInt || format.kind == FormatInfo::Kind::SNorm
					|| format.kind == FormatInfo::Kind::PackedSNorm;
				valueType = signedValue ? types.intType : types.uintType;
				valueIsFloat = format.kind != FormatInfo::Kind::UInt && format.kind != FormatInfo::Kind::SInt;
				// an extract has the type of what it extracts from, so a signed one reads the word as signed
				const Id extracted = builder.encodeOp(signedValue ? Opcode::BitFieldSExtract : Opcode::BitFieldUExtract,
					valueType, { signedValue ? builder.encodeBitcast(types.intType, word) : word,
						builder.declareConstantScalar<uint32_t>(bit), builder.declareConstantScalar<uint32_t>(width) });
				if (format.kind == FormatInfo::Kind::UNorm || format.kind == FormatInfo::Kind::PackedUNorm) {
					value = builder.encodeArithBinop(Opcode::FMul, types.floatType,
						builder.encodeConvertUToF(types.floatType, extracted),
						builder.declareConstantScalar<float>(1.0f / float((uint64_t(1) << width) - 1)));
				} else if (format.kind == FormatInfo::Kind::SNorm || format.kind == FormatInfo::Kind::PackedSNorm) {
					value = builder.encodeArithBinop(Opcode::FMul, types.floatType,
						builder.encodeOp(Opcode::ConvertSToF, types.floatType, { extracted }),
						builder.declareConstantScalar<float>(1.0f / float((uint64_t(1) << (width - 1)) - 1)));
					value = builder.encodeFMax(types.floatType, value, builder.declareConstantScalar<float>(-1.0f));
				} else {
					value = extracted;
				}
			}
			if (scalar.backingType == Type::BackingType::FloatingPoint && !valueIsFloat) {
				value = format.kind == FormatInfo::Kind::SInt
					? builder.encodeOp(Opcode::ConvertSToF, types.floatType, { value })
					: builder.encodeConvertUToF(types.floatType, value);
			} else if (scalar.backingType == Type::BackingType::Integer && valueIsFloat) {
				value = builder.encodeOp(scalar.integerIsSigned ? Opcode::ConvertFToS : Opcode::ConvertFToU, targetScalar, { value });
			} else if (scalar.backingType == Type::BackingType::Integer && valueType != targetScalar) {
				value = builder.encodeBitcast(targetScalar, value);
			}
			components.push_back(value);
		}
		while (components.size() < targetComponents) {
			const bool one = components.size() == 3;
			components.push_back(scalar.backingType == Type::BackingType::FloatingPoint
				? builder.declareConstantScalar<float>(one ? 1.0f : 0.0f)
				: scalar.integerIsSigned ? builder.declareConstantScalar<int32_t>(one ? 1 : 0)
				: builder.declareConstantScalar<uint32_t>(one ? 1 : 0));
		}
		const Id loaded = target.backingType == Type::BackingType::Vector
			? construct(builder, targetType, components) : components.front();
		builder.encodeBranch(mergeBlock);
		builder.insertLabel(fallbackBlock);
		components.clear();
		for (uint32_t component = 0; component < targetComponents; ++component) {
			components.push_back(scalar.backingType == Type::BackingType::FloatingPoint
				? builder.declareConstantScalar<float>(0.0f)
				: scalar.integerIsSigned ? builder.declareConstantScalar<int32_t>(0)
				: builder.declareConstantScalar<uint32_t>(0));
		}
		const Id fallback = target.backingType == Type::BackingType::Vector
			? construct(builder, targetType, components) : components.front();
		builder.encodeBranch(mergeBlock);
		builder.insertLabel(mergeBlock);
		return builder.encodePhi(targetType, { { loaded, loadBlock }, { fallback, fallbackBlock } });
	}

	Id buildVertexValue(Builder& builder, const CommonTypes& types, TypeImporter& importer,
		const ModuleInterface& source, uint32_t sourceType, uint32_t& location, Id metadata,
		Id vertexIndex, Id instanceIndex, uint32_t controlPoints, const Indium::VertexDescriptor& descriptor,
		Indium::TessellationControlPointIndexType controlIndexType) {
		const auto& type = source.types.at(sourceType);
		if (type.opcode == 30) {
			std::vector<Id> members;
			for (uint32_t member: type.operands) {
				members.push_back(buildVertexValue(builder, types, importer, source, member, location, metadata,
					vertexIndex, instanceIndex, controlPoints, descriptor, controlIndexType));
			}
			return construct(builder, importer.get(sourceType), members);
		}
		const Id result = fetchAttribute(builder, types, metadata, vertexIndex, instanceIndex,
			controlPoints, descriptor, location, importer.get(sourceType), controlIndexType);
		++location;
		return result;
	}

	VkShaderModule makeModule(const std::shared_ptr<Indium::PrivateDevice>& device, Builder& builder) {
		size_t size = 0;
		void* bytes = builder.finalize(size);
		VkShaderModuleCreateInfo info {};
		info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		info.codeSize = size;
		info.pCode = static_cast<const uint32_t*>(bytes);
		VkShaderModule module = VK_NULL_HANDLE;
		const auto status = Indium::DynamicVK::vkCreateShaderModule(device->device(), &info, nullptr, &module);
		std::free(bytes);
		if (status != VK_SUCCESS) throw std::runtime_error("Vulkan rejected a generated tessellation stage");
		return module;
	}

	VkShaderModule makeVertexModule(const std::shared_ptr<Indium::PrivateDevice>& device,
		const ModuleInterface& interface, const Indium::FunctionInfo& function,
		const Indium::RenderPipelineDescriptor& descriptor, uint32_t controlPoints, uint32_t hiddenPatchLocation) {
		Builder builder;
		builder.setVersion(1, 5);
		builder.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
		builder.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
		builder.requireCapability(Iridium::SPIRV::Capability::Shader);
		builder.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
		builder.requireCapability(Iridium::SPIRV::Capability::Int64);
		builder.requireCapability(Iridium::SPIRV::Capability::DrawParameters);
		builder.requireExtension("SPV_KHR_physical_storage_buffer");
		const auto types = commonTypes(builder);
		TypeImporter importer(builder, interface);
		const auto push = pushConstants(builder, types);
		const Id vertexIndexVar = builtin(builder, Storage::Input, types.uintType, Iridium::SPIRV::BuiltinID::VertexIndex);
		const Id instanceIndexVar = builtin(builder, Storage::Input, types.uintType, Iridium::SPIRV::BuiltinID::InstanceIndex);
		const Id baseInstanceVar = builtin(builder, Storage::Input, types.uintType, Iridium::SPIRV::BuiltinID::BaseInstance);
		struct Output { Id variable; uint32_t sourceType; uint32_t location; };
		std::vector<Output> outputs;
		for (const auto& value: interface.values) {
			if (!value.patch || function.patchIDPatchLocation == value.location
				|| function.instanceIDPatchLocation == value.location || function.baseInstancePatchLocation == value.location) continue;
			outputs.push_back({ variable(builder, Storage::Output, importer.get(value.sourceType), value.location),
				value.sourceType, value.location });
		}
		const Id hiddenPatch = variable(builder, Storage::Output, types.uintType, hiddenPatchLocation);
		const Id hiddenInstance = variable(builder, Storage::Output, types.uintType, hiddenPatchLocation + 1);
		const Id hiddenBaseInstance = variable(builder, Storage::Output, types.uintType, hiddenPatchLocation + 2);
		const auto functionID = builder.declareFunction(types.functionType).id;
		builder.addEntryPoint({ Iridium::SPIRV::ExecutionModel::Vertex, functionID, "main", {}, {} });
		builder.beginFunction(functionID);
		builder.referenceGlobalVariable(vertexIndexVar);
		builder.referenceGlobalVariable(instanceIndexVar);
		builder.referenceGlobalVariable(baseInstanceVar);
		builder.referenceGlobalVariable(push.variable);
		const Id metadata = metadataAddress(builder, types, push);
		const Id vertexIndex = builder.encodeLoad(types.uintType, vertexIndexVar);
		const Id instanceIndex = builder.encodeLoad(types.uintType, instanceIndexVar);
		for (const auto& output: outputs) {
			uint32_t location = output.location;
			builder.encodeStore(output.variable, buildVertexValue(builder, types, importer, interface,
				output.sourceType, location, metadata, vertexIndex, instanceIndex, 1,
				*descriptor.vertexDescriptor, descriptor.tessellationControlPointIndexType));
			builder.referenceGlobalVariable(output.variable);
		}
		builder.encodeStore(hiddenPatch, vertexIndex);
		builder.encodeStore(hiddenInstance, instanceIndex);
		builder.encodeStore(hiddenBaseInstance, builder.encodeLoad(types.uintType, baseInstanceVar));
		builder.referenceGlobalVariable(hiddenPatch);
		builder.referenceGlobalVariable(hiddenInstance);
		builder.referenceGlobalVariable(hiddenBaseInstance);
		builder.encodeReturn();
		builder.endFunction();
		return makeModule(device, builder);
	}

	Id adjustedFactor(Builder& builder, const CommonTypes& types, Id factor, Id scale,
		const Indium::RenderPipelineDescriptor& descriptor) {
		if (descriptor.tessellationFactorScaleEnabled) factor = builder.encodeArithBinop(Opcode::FMul, types.floatType, factor, scale);
		const Id positive = builder.encodeFOrdGreaterThan(factor, builder.declareConstantScalar<float>(0.0f));
		factor = builder.encodeGLSLOp(Iridium::SPIRV::GLSLOpcode::FMin, types.floatType,
			{ factor, builder.declareConstantScalar<float>(descriptor.maxTessellationFactor) });
		const Id safe = builder.encodeFMax(types.floatType, factor, builder.declareConstantScalar<float>(1.0f));
		Id rounded = safe;
		if (descriptor.tessellationPartitionMode == Indium::TessellationPartitionMode::Integer) {
			rounded = builder.encodeGLSLOp(Iridium::SPIRV::GLSLOpcode::Ceil, types.floatType, { safe });
		} else if (descriptor.tessellationPartitionMode == Indium::TessellationPartitionMode::Pow2) {
			const Id exponent = builder.encodeGLSLOp(Iridium::SPIRV::GLSLOpcode::Ceil, types.floatType,
				{ builder.encodeGLSLOp(Iridium::SPIRV::GLSLOpcode::Log2, types.floatType, { safe }) });
			rounded = builder.encodePow(types.floatType, builder.declareConstantScalar<float>(2.0f), exponent);
		}
		return builder.encodeOp(Opcode::Select, types.floatType,
			{ positive, rounded, builder.declareConstantScalar<float>(0.0f) });
	}

	VkShaderModule makeControlModule(const std::shared_ptr<Indium::PrivateDevice>& device,
		const ModuleInterface& interface, const Indium::FunctionInfo& function,
		const Indium::RenderPipelineDescriptor& descriptor, uint32_t controlPoints, uint32_t hiddenPatchLocation) {
		Builder builder;
		builder.setVersion(1, 5);
		builder.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
		builder.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
		builder.requireCapability(Iridium::SPIRV::Capability::Shader);
		builder.requireCapability(Iridium::SPIRV::Capability::Tessellation);
		builder.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
		builder.requireCapability(Iridium::SPIRV::Capability::Int64);
		builder.requireExtension("SPV_KHR_physical_storage_buffer");
		const auto types = commonTypes(builder);
		TypeImporter importer(builder, interface);
		const auto push = pushConstants(builder, types);
		Type uintArray(Type::ArrayTag {}, types.uintType, 1, sizeof(uint32_t), alignof(uint32_t));
		uintArray.layoutFree = true;
		const Id uintArrayType = builder.declareType(uintArray);
		const Id invocationVar = builtin(builder, Storage::Input, types.uintType, Iridium::SPIRV::BuiltinID::InvocationId);
		struct Pair { Id input; Id output; Id elementType; uint32_t sourceType; uint32_t location; bool patch; };
		std::vector<Pair> values;
		for (const auto& value: interface.values) {
			if (value.patch && (function.patchIDPatchLocation == value.location
				|| function.instanceIDPatchLocation == value.location || function.baseInstancePatchLocation == value.location)) continue;
			const uint32_t elementSource = value.patch ? value.sourceType : importer.arrayElementSource(value.sourceType);
			const Id element = importer.get(elementSource);
			Type array(Type::ArrayTag {}, element, value.patch ? 1 : controlPoints,
				builder.reverseLookupType(element)->size * (value.patch ? 1 : controlPoints),
				builder.reverseLookupType(element)->alignment);
			array.layoutFree = true;
			const Id arrayType = builder.declareType(array);
			values.push_back({ value.patch ? variable(builder, Storage::Input, arrayType, value.location) : 0,
				variable(builder, Storage::Output, value.patch ? element : arrayType, value.location, value.patch),
				element, elementSource, value.location, value.patch });
		}
		const Id hiddenPatchInput = variable(builder, Storage::Input, uintArrayType, hiddenPatchLocation);
		const Id hiddenInstanceInput = variable(builder, Storage::Input, uintArrayType, hiddenPatchLocation + 1);
		const Id hiddenBaseInput = variable(builder, Storage::Input, uintArrayType, hiddenPatchLocation + 2);
		Id instanceOutput = 0, baseOutput = 0, patchOutput = 0;
		if (function.instanceIDPatchLocation) {
			instanceOutput = variable(builder, Storage::Output, types.uintType, *function.instanceIDPatchLocation, true);
		}
		if (function.baseInstancePatchLocation) {
			baseOutput = variable(builder, Storage::Output, types.uintType, *function.baseInstancePatchLocation, true);
		}
		if (function.patchIDPatchLocation) patchOutput = variable(builder, Storage::Output, types.uintType, *function.patchIDPatchLocation, true);

		Type outerType(Type::ArrayTag {}, types.floatType, 4, 4 * sizeof(float), alignof(float));
		outerType.layoutFree = true;
		Type innerType(Type::ArrayTag {}, types.floatType, 2, 2 * sizeof(float), alignof(float));
		innerType.layoutFree = true;
		const Id outerArray = builder.declareType(outerType), innerArray = builder.declareType(innerType);
		const Id outer = builtin(builder, Storage::Output, outerArray, Iridium::SPIRV::BuiltinID::TessLevelOuter, true);
		const Id inner = builtin(builder, Storage::Output, innerArray, Iridium::SPIRV::BuiltinID::TessLevelInner, true);
		const auto functionID = builder.declareFunction(types.functionType).id;
		builder.addEntryPoint({ Iridium::SPIRV::ExecutionModel::TessellationControl, functionID, "main", {}, {} });
		builder.addExecutionMode(functionID, { Iridium::SPIRV::ExecutionMode::OutputVertices, false, { controlPoints } });
		builder.beginFunction(functionID);
		builder.referenceGlobalVariable(invocationVar);
		builder.referenceGlobalVariable(push.variable);
		builder.referenceGlobalVariable(hiddenPatchInput);
		builder.referenceGlobalVariable(hiddenInstanceInput);
		builder.referenceGlobalVariable(hiddenBaseInput);
		builder.referenceGlobalVariable(outer);
		builder.referenceGlobalVariable(inner);
		for (const auto& value: values) {
			if (value.input) builder.referenceGlobalVariable(value.input);
			builder.referenceGlobalVariable(value.output);
		}
		if (instanceOutput) builder.referenceGlobalVariable(instanceOutput);
		if (baseOutput) builder.referenceGlobalVariable(baseOutput);
		if (patchOutput) builder.referenceGlobalVariable(patchOutput);
		const Id invocation = builder.encodeLoad(types.uintType, invocationVar);
		const Id zero = builder.declareConstantScalar<uint32_t>(0);
		const Id patch = builder.encodeLoad(types.uintType,
			builder.encodeAccessChain(pointer(builder, Storage::Input, types.uintType), hiddenPatchInput, { zero }));
		const Id metadata = metadataAddress(builder, types, push);
		const Id patchIndexAddress = loadAt(builder, types, metadata,
			offsetof(Indium::TessellationDrawMetadata, patchIndexAddress), types.ulongType, 8);
		const Id patchIndexLength = loadAt(builder, types, metadata,
			offsetof(Indium::TessellationDrawMetadata, patchIndexLength), types.ulongType, 8);
		const Id selectedPatch = optionalIndex(builder, types, patchIndexAddress, patchIndexLength, patch);
		const Id instance = builder.encodeLoad(types.uintType,
			builder.encodeAccessChain(pointer(builder, Storage::Input, types.uintType), hiddenInstanceInput, { zero }));
		const Id baseInstance = builder.encodeLoad(types.uintType,
			builder.encodeAccessChain(pointer(builder, Storage::Input, types.uintType), hiddenBaseInput, { zero }));
		for (const auto& value: values) {
			if (value.patch) continue;
			const Id outputPointer = pointer(builder, Storage::Output, value.elementType);
			const Id vertexIndex = builder.encodeArithBinop(Opcode::IAdd, types.uintType,
				builder.encodeArithBinop(Opcode::IMul, types.uintType, selectedPatch,
					builder.declareConstantScalar<uint32_t>(controlPoints)), invocation);
			uint32_t location = value.location;
			const Id loaded = buildVertexValue(builder, types, importer, interface, value.sourceType,
				location, metadata, vertexIndex, instance, controlPoints, *descriptor.vertexDescriptor,
				descriptor.tessellationControlPointIndexType);
			builder.encodeStore(builder.encodeAccessChain(outputPointer, value.output, { invocation }), loaded);
		}
		const Id first = builder.encodeOp(Opcode::IEqual, types.boolType, { invocation, zero });
		const Id firstBlock = builder.reserveResultID(), mergeBlock = builder.reserveResultID();
		builder.encodeSelectionMerge(mergeBlock);
		builder.encodeBranchConditional(first, firstBlock, mergeBlock);
		builder.insertLabel(firstBlock);
		for (const auto& value: values) {
			if (!value.patch) continue;
			const Id inputPointer = pointer(builder, Storage::Input, value.elementType);
			builder.encodeStore(value.output, builder.encodeLoad(value.elementType,
				builder.encodeAccessChain(inputPointer, value.input, { zero })));
		}
		if (instanceOutput) builder.encodeStore(instanceOutput, instance);
		if (baseOutput) builder.encodeStore(baseOutput, baseInstance);
		if (patchOutput) builder.encodeStore(patchOutput, selectedPatch);
		const Id instanceOrdinal = builder.encodeArithBinop(Opcode::ISub, types.uintType, instance, baseInstance);
		Id record = zero;
		if (descriptor.tessellationFactorStepFunction == Indium::TessellationFactorStepFunction::PerPatch
			|| descriptor.tessellationFactorStepFunction == Indium::TessellationFactorStepFunction::PerPatchAndPerInstance) record = patch;
		Id factorAddress = loadAt(builder, types, metadata, offsetof(Indium::TessellationDrawMetadata, factorAddress), types.ulongType, 8);
		if (descriptor.tessellationFactorStepFunction == Indium::TessellationFactorStepFunction::PerInstance
			|| descriptor.tessellationFactorStepFunction == Indium::TessellationFactorStepFunction::PerPatchAndPerInstance) {
			const Id stride = loadAt(builder, types, metadata, offsetof(Indium::TessellationDrawMetadata, factorInstanceStride), types.uintType, 4);
			factorAddress = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, factorAddress,
				builder.encodeArithBinop(Opcode::IMul, types.ulongType, toUlong(builder, types, instanceOrdinal), toUlong(builder, types, stride)));
		}
		const uint32_t factorSize = function.patchType == Indium::PatchType::Triangle ? 8 : 12;
		factorAddress = builder.encodeArithBinop(Opcode::IAdd, types.ulongType, factorAddress,
			builder.encodeArithBinop(Opcode::IMul, types.ulongType, toUlong(builder, types, record),
				builder.declareConstantScalar<uint64_t>(factorSize)));
		const Id scale = loadAt(builder, types, metadata, offsetof(Indium::TessellationDrawMetadata, factorScale), types.floatType, 4);
		std::vector<Id> factors;
		for (uint32_t word = 0; word < factorSize / 4; ++word) {
			const Id packed = loadAt(builder, types, factorAddress, uint64_t(word) * 4, types.uintType, 4);
			const Id pair = builder.encodeGLSLOp(Iridium::SPIRV::GLSLOpcode::UnpackHalf2x16, types.vec2Type, { packed });
			for (uint32_t lane = 0; lane < 2; ++lane) {
				factors.push_back(adjustedFactor(builder, types,
					builder.encodeCompositeExtract(types.floatType, pair, { lane }), scale, descriptor));
			}
		}
		const uint32_t edgeCount = function.patchType == Indium::PatchType::Triangle ? 3 : 4;
		for (uint32_t edge = 0; edge < 4; ++edge) {
			const Id value = edge < edgeCount ? factors[edge] : builder.declareConstantScalar<float>(1.0f);
			builder.encodeStore(builder.encodeAccessChain(pointer(builder, Storage::Output, types.floatType), outer,
				{ builder.declareConstantScalar<uint32_t>(edge) }), value);
		}
		const uint32_t firstInner = edgeCount;
		for (uint32_t index = 0; index < 2; ++index) {
			const Id value = firstInner + index < factors.size() ? factors[firstInner + index]
				: builder.declareConstantScalar<float>(1.0f);
			builder.encodeStore(builder.encodeAccessChain(pointer(builder, Storage::Output, types.floatType), inner,
				{ builder.declareConstantScalar<uint32_t>(index) }), value);
		}
		builder.encodeBranch(mergeBlock);
		builder.insertLabel(mergeBlock);
		builder.encodeReturn();
		builder.endFunction();
		return makeModule(device, builder);
	}
}

Indium::TessellationStages::TessellationStages(std::shared_ptr<PrivateDevice> device,
	const PrivateFunction& function, const RenderPipelineDescriptor& descriptor): _device(std::move(device)) {
	_controlPointCount = std::max(function.functionInfo().patchControlPointCount, 1u);
	if (_controlPointCount > 32) throw std::runtime_error("A post-tessellation function has too many control points");
	const auto interface = readInterface(function.library()->words(function.name()), function.name(), function.functionInfo());
	const auto& functionInfo = function.functionInfo();
	const bool needsVertexDescriptor = std::any_of(interface.values.begin(), interface.values.end(), [&](const auto& value) {
		return functionInfo.patchIDPatchLocation != value.location && functionInfo.instanceIDPatchLocation != value.location
			&& functionInfo.baseInstancePatchLocation != value.location;
	});
	if (needsVertexDescriptor && !descriptor.vertexDescriptor) {
		throw std::runtime_error("A post-tessellation pipeline with stage input needs a vertex descriptor");
	}
	uint32_t hiddenInstanceLocation = 0;
	for (const auto& value: interface.values) hiddenInstanceLocation = std::max(hiddenInstanceLocation, value.location + 8);
	try {
		_vertexModule = makeVertexModule(_device, interface, function.functionInfo(), descriptor,
			_controlPointCount, hiddenInstanceLocation);
		_controlModule = makeControlModule(_device, interface, function.functionInfo(), descriptor,
			_controlPointCount, hiddenInstanceLocation);
	} catch (...) {
		DynamicVK::vkDestroyShaderModule(_device->device(), _vertexModule, nullptr);
		throw;
	}
}

Indium::TessellationStages::~TessellationStages() {
	DynamicVK::vkDestroyShaderModule(_device->device(), _controlModule, nullptr);
	DynamicVK::vkDestroyShaderModule(_device->device(), _vertexModule, nullptr);
}
