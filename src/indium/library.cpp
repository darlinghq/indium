#include <indium/library.private.hpp>
#include <indium/argument-encoder.private.hpp>
#include <indium/device.private.hpp>
#include <indium/sampler.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/texture.hpp>
#include <indium/spirv-scan.private.hpp>
#include <indium/shader-capabilities.private.hpp>
#include <iridium/spirv.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <cstring>

namespace {
	using ImageShapes = std::unordered_map<std::string, std::unordered_map<uint32_t, Indium::ImageShape>>;
	ImageShapes spirvImageShapes(const Indium::SpirvScan& scan);

	using Capability = Iridium::SPIRV::Capability;
	constexpr struct {
		Capability capability;
		VkSubgroupFeatureFlagBits flag;
		const char* name;
	} subgroupFeatures[] = {
		{ Capability::GroupNonUniformClustered, VK_SUBGROUP_FEATURE_CLUSTERED_BIT, "VK_SUBGROUP_FEATURE_CLUSTERED_BIT" },
		{ Capability::GroupNonUniformShuffle, VK_SUBGROUP_FEATURE_SHUFFLE_BIT, "VK_SUBGROUP_FEATURE_SHUFFLE_BIT" },
		{ Capability::GroupNonUniformShuffleRelative, VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT, "VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT" },
		{ Capability::GroupNonUniformBallot, VK_SUBGROUP_FEATURE_BALLOT_BIT, "VK_SUBGROUP_FEATURE_BALLOT_BIT" },
		{ Capability::GroupNonUniformArithmetic, VK_SUBGROUP_FEATURE_ARITHMETIC_BIT, "VK_SUBGROUP_FEATURE_ARITHMETIC_BIT" },
		{ Capability::GroupNonUniformQuad, VK_SUBGROUP_FEATURE_QUAD_BIT, "VK_SUBGROUP_FEATURE_QUAD_BIT" },
		{ Capability::GroupNonUniformVote, VK_SUBGROUP_FEATURE_VOTE_BIT, "VK_SUBGROUP_FEATURE_VOTE_BIT" },
		{ Capability::GroupNonUniform, VK_SUBGROUP_FEATURE_BASIC_BIT, "VK_SUBGROUP_FEATURE_BASIC_BIT" },
	};

	std::string missingModuleFeature(const Indium::SpirvScan& scan, const Indium::ShaderCapabilityFeatures& features) {
		using namespace Indium;
		const auto& capabilities = scan.capabilities;
		if (auto missing = missingVulkanMemoryModel(capabilities, features)) return missing;
		if (scan.usesSubgroupExtendedTypes && !features.shaderSubgroupExtendedTypes) return "shaderSubgroupExtendedTypes";
		if (capabilities.count(SpirvCapability::DemoteToHelperInvocation) && !features.shaderDemoteToHelperInvocation) {
			return "shaderDemoteToHelperInvocation";
		}
		if (capabilities.count(SpirvCapability::Int64ImageEXT) && !features.shaderImageInt64Atomics) return "shaderImageInt64Atomics";
		if (capabilities.count(SpirvCapability::SampleRateShading) && !features.sampleRateShading) return "sampleRateShading";
		if ((capabilities.count(SpirvCapability::ImageCubeArray) || capabilities.count(SpirvCapability::SampledCubeArray))
			&& !features.imageCubeArray) return "imageCubeArray";
		for (const auto& subgroup: subgroupFeatures) {
			if (capabilities.count(static_cast<uint32_t>(subgroup.capability)) && !(features.subgroupOperations & subgroup.flag)) {
				return subgroup.name;
			}
		}
		// Check the integer buffer capabilities before loading the module. Other optional
		// capabilities can have their own pipeline-specific error paths.
		std::set<uint32_t> bufferCapabilities;
		for (auto capability: { SpirvCapability::Int8, SpirvCapability::Int64, SpirvCapability::StorageBuffer8BitAccess }) {
			if (capabilities.count(capability)) bufferCapabilities.insert(capability);
		}
		auto missing = missingShaderCapabilities(bufferCapabilities, features);
		return missing.empty() ? std::string{} : std::move(missing.front());
	}

	// OpImageQueryLod requires ImageQuery. Most libraries need no LOD rewrite.
	bool mayQueryImageLod(const char* data, size_t length) {
		constexpr uint32_t opCapability = 17;
		for (size_t offset = 5 * sizeof(uint32_t); offset + 2 * sizeof(uint32_t) <= length; offset += 2 * sizeof(uint32_t)) {
			uint32_t instruction[2];
			std::memcpy(instruction, data + offset, sizeof(instruction));
			if (instruction[0] != ((2u << 16) | opCapability)) break;
			if (instruction[1] == static_cast<uint32_t>(Capability::ImageQuery)) return true;
		}
		return false;
	}
};

Indium::Function::~Function() {};
Indium::Library::~Library() {};

std::shared_ptr<Indium::Device> Indium::PrivateFunction::device() {
	return _privateDevice;
};

Indium::FunctionType Indium::PrivateFunction::functionType() const {
	return _functionInfo.functionType;
};

const std::vector<Indium::ArgumentInfo>& Indium::PrivateFunction::argumentInfo() const {
	return _functionInfo.arguments;
};

const std::vector<Indium::FunctionConstantInfo>& Indium::PrivateFunction::functionConstants() const {
	return _functionInfo.functionConstants;
};

const std::vector<Indium::ArgumentBufferInfo>& Indium::PrivateFunction::argumentBuffers() const {
	return _functionInfo.argumentBuffers;
};

std::shared_ptr<Indium::ArgumentEncoder> Indium::PrivateFunction::newArgumentEncoder(size_t bufferIndex) {
	for (const auto& info: _functionInfo.argumentBuffers) {
		if (info.index == bufferIndex) {
			return std::make_shared<PrivateArgumentEncoder>(_privateDevice, info);
		}
	}
	for (const auto& argument: _functionInfo.arguments) {
		if (argument.kind == ArgumentKind::Buffer && argument.index == bufferIndex && argument.bufferData.argumentBuffer) {
			return std::make_shared<PrivateArgumentEncoder>(_privateDevice, argument.bufferData);
		}
	}
	return nullptr;
};

const VkSpecializationInfo* Indium::PrivateFunction::specializationInfo() const {
	return _specializationEntries.empty() ? nullptr : &_specializationInfo;
};

// A specialization constant of `type` with the value `bits`, stored as a scalar of the type's size (a VkBool32 for
// a Bool) at the start of whole words, which the compute pipeline appends to its own.
void Indium::PrivateFunction::addSpecialization(uint32_t id, FunctionConstantType type, uint64_t bits) {
	size_t size = sizeof(uint32_t);
	switch (type) {
		case FunctionConstantType::Char:
		case FunctionConstantType::UChar:
			size = sizeof(uint8_t);
			break;
		case FunctionConstantType::Short:
		case FunctionConstantType::UShort:
		case FunctionConstantType::Half:
			size = sizeof(uint16_t);
			break;
		case FunctionConstantType::Long:
		case FunctionConstantType::ULong:
			size = sizeof(uint64_t);
			break;
		default:
			break;
	}

	VkSpecializationMapEntry entry {};
	entry.constantID = id;
	entry.offset = _specializationData.size() * sizeof(uint32_t);
	entry.size = size;
	_specializationEntries.push_back(entry);

	_specializationData.resize(_specializationData.size() + (size + sizeof(uint32_t) - 1) / sizeof(uint32_t), 0);
	auto* destination = reinterpret_cast<uint8_t*>(_specializationData.data()) + entry.offset;
	uint8_t byte = static_cast<uint8_t>(bits);
	uint16_t half = static_cast<uint16_t>(bits);
	uint32_t word = static_cast<uint32_t>(bits);
	const void* source = size == sizeof(uint8_t) ? static_cast<const void*>(&byte)
		: size == sizeof(uint16_t) ? static_cast<const void*>(&half)
		: size == sizeof(uint32_t) ? static_cast<const void*>(&word) : static_cast<const void*>(&bits);
	memcpy(destination, source, size);
};

bool Indium::PrivateFunction::specialize(const FunctionConstantValues& values, std::string& errorMessage) {
	_specializationEntries.clear();
	_specializationData.clear();

	// A set of values is commonly shared by several functions, each of which declares only the constants
	// it uses, so a value for a constant this function does not have is not an error. A value of another
	// type than the constant it names is.
	for (const auto& constant: _functionInfo.functionConstants) {
		auto byIndex = values.byIndex().find(constant.index);
		auto byName = values.byName().find(constant.name);
		auto differs = [&](const FunctionConstantValues::Value& value) {
			return value.type != constant.type || value.componentCount() != constant.componentCount();
		};
		if ((byIndex != values.byIndex().end() && differs(byIndex->second)) ||
			(byName != values.byName().end() && differs(byName->second))) {
			errorMessage = "the value for function constant " + std::to_string(constant.index) + " ('" + constant.name + "') has another type than the constant";
			return false;
		}
	}

	// by name and by index may both name a constant; the index wins
	for (const auto& constant: _functionInfo.functionConstants) {
		const FunctionConstantValues::Value* value = nullptr;
		auto byIndex = values.byIndex().find(constant.index);
		if (byIndex != values.byIndex().end()) {
			value = &byIndex->second;
		} else {
			auto byName = values.byName().find(constant.name);
			if (byName != values.byName().end()) {
				value = &byName->second;
			}
		}

		addSpecialization(constant.specializationID, constant.type, value ? value->component(0) : 0);
		for (size_t component = 1; component < constant.componentCount(); ++component) {
			addSpecialization(constant.componentSpecializationIDs[component - 1], constant.type, value ? value->component(component) : 0);
		}
		addSpecialization(constant.definedSpecializationID, FunctionConstantType::Bool, value ? 1 : 0);
	}

	_specializationInfo.mapEntryCount = _specializationEntries.size();
	_specializationInfo.pMapEntries = _specializationEntries.data();
	_specializationInfo.dataSize = _specializationData.size() * sizeof(uint32_t);
	_specializationInfo.pData = _specializationData.data();
	return true;
};

std::shared_ptr<Indium::Device> Indium::PrivateLibrary::device() {
	return _privateDevice;
};

void Indium::PrivateFunction::copySpecialization(const PrivateFunction& other) {
	_specializationEntries = other._specializationEntries;
	_specializationData = other._specializationData;
	_specializationInfo.mapEntryCount = _specializationEntries.size();
	_specializationInfo.pMapEntries = _specializationEntries.data();
	_specializationInfo.dataSize = _specializationData.size() * sizeof(uint32_t);
	_specializationInfo.pData = _specializationData.data();
};

Indium::PrivateFunction::PrivateFunction(std::shared_ptr<PrivateLibrary> library, const std::string& name, const FunctionInfo& functionInfo):
	_library(library),
	_privateDevice(library->privateDevice()),
	_functionInfo(functionInfo)
{
	_name = name;
};

namespace {
	std::unordered_map<std::string, std::optional<std::set<uint32_t>>> spirvComparisonSamplers(const uint32_t* words, size_t wordCount);
	constexpr uint32_t spirvDecorationPerPrimitiveEXT = 5271;

	// A source module can declare mesh shading because another entry in the source uses it.
	void removeUnusedMeshShading(std::vector<uint32_t>& words) {
		std::optional<size_t> capability;
		std::optional<size_t> extension;
		for (size_t at = 5; at < words.size();) {
			const uint32_t count = words[at] >> 16;
			const uint32_t opcode = words[at] & 0xffff;
			if (count == 0 || count > words.size() - at) return;
			if ((opcode == 15 && count >= 4 && (words[at + 1] == 5364 || words[at + 1] == 5365)) ||
				(opcode == 71 && count >= 3 && words[at + 2] == spirvDecorationPerPrimitiveEXT) ||
				(opcode == 72 && count >= 4 && words[at + 3] == spirvDecorationPerPrimitiveEXT)) return;
			if (opcode == 17 && count == 2 && words[at + 1] == Indium::SpirvCapability::MeshShadingEXT) capability = at;
			if (opcode == 10 && count >= 2) {
				size_t end = 0;
				std::string name;
				if (Indium::readSpirvLiteralString(words, at + 1, at + count, name, end) && name == "SPV_EXT_mesh_shader") {
					extension = at;
				}
			}
			at += count;
		}
		if (capability && extension && *capability >= *extension) return;
		if (extension) {
			words.erase(words.begin() + *extension, words.begin() + *extension + (words[*extension] >> 16));
		}
		if (capability) words.erase(words.begin() + *capability, words.begin() + *capability + 2);
	}
};

Indium::PrivateLibrary::PrivateLibrary(std::shared_ptr<PrivateDevice> device, const char* data, size_t dataLength,
	std::unordered_map<std::string, FunctionInfo> functionInfos,
	std::unordered_map<std::string, std::vector<uint32_t>> entryPointWords, bool metalTextureLodQueries):
	_privateDevice(device),
	_functionInfos(functionInfos),
	_entryPointWords(std::move(entryPointWords))
{
	std::vector<uint32_t> lodQueries;
	if (_entryPointWords.empty() && metalTextureLodQueries && dataLength % sizeof(uint32_t) == 0
		&& mayQueryImageLod(data, dataLength)) {
		lodQueries.resize(dataLength / sizeof(uint32_t));
		std::memcpy(lodQueries.data(), data, dataLength);
		rewriteMetalLodQueries(lodQueries, _functionInfos);
		data = reinterpret_cast<const char*>(lodQueries.data());
		dataLength = lodQueries.size() * sizeof(uint32_t);
	}
	// A device may not be given a module that declares a capability for a feature it lacks. Make each interface
	// variable that needs such a feature private, then refuse only the entry points that used it.
	std::vector<uint32_t> withoutUnsupportedStageIO;
	const auto* initialWords = reinterpret_cast<const uint32_t*>(data);
	const uint32_t declaredStageIO = _entryPointWords.empty()
		? spirvDeclaredStageIOFeatures(initialWords, dataLength / sizeof(uint32_t)) : 0;
	auto removeStageIO = [&](StageIOFeature feature, bool supported) {
		if (!(declaredStageIO & stageIOFeatureBit(feature))) return;
		const auto* words = reinterpret_cast<const uint32_t*>(data);
		size_t wordCount = dataLength / sizeof(uint32_t);
		std::unordered_set<std::string> functions;
		if (!spirvStageIOFeatureFunctions(words, wordCount, feature, functions)) return;
		if (!supported) {
			if (withoutUnsupportedStageIO.empty()) {
				withoutUnsupportedStageIO.assign(words, words + wordCount);
			}
			functions.clear();
			if (!spirvWithoutStageIOFeature(withoutUnsupportedStageIO, feature, functions)) return;
			data = reinterpret_cast<const char*>(withoutUnsupportedStageIO.data());
			dataLength = withoutUnsupportedStageIO.size() * sizeof(uint32_t);
		}
		for (const auto& name: functions) {
			auto info = _functionInfos.find(name);
			if (info == _functionInfos.end()) continue;
			info->second.stageIOFeatures |= stageIOFeatureBit(feature);
			if (!supported) {
				info->second.unsupportedStageIOFeatures |= stageIOFeatureBit(feature);
				if (feature == StageIOFeature::StencilExport) info->second.writesStencilUnsupported = true;
			}
		}
	};
	removeStageIO(StageIOFeature::StencilExport, !!(_privateDevice->features() & PrivateDevice::Feature::ShaderStencilExport));
	removeStageIO(StageIOFeature::Layer, _privateDevice->shaderOutputLayerEnabled());
	removeStageIO(StageIOFeature::ViewportIndex,
		_privateDevice->shaderOutputViewportIndexEnabled() && _privateDevice->multiViewportEnabled());
	removeStageIO(StageIOFeature::ClipDistance, _privateDevice->shaderClipDistanceEnabled());
	removeStageIO(StageIOFeature::SampleRateShading, _privateDevice->sampleRateShadingEnabled());
	removeStageIO(StageIOFeature::PrimitiveId, _privateDevice->geometryShaderEnabled());
	removeStageIO(StageIOFeature::DrawParameters, _privateDevice->shaderDrawParametersEnabled());
	removeStageIO(StageIOFeature::PostDepthCoverage, !!(_privateDevice->features() & PrivateDevice::Feature::PostDepthCoverage));
	const auto markSeparateStageIO = [&](StageIOFeature feature, bool supported) {
		for (const auto& [name, words]: _entryPointWords) {
			if (!(spirvDeclaredStageIOFeatures(words.data(), words.size()) & stageIOFeatureBit(feature))) continue;
			auto info = _functionInfos.find(name);
			if (info == _functionInfos.end()) continue;
			info->second.stageIOFeatures |= stageIOFeatureBit(feature);
			if (!supported) {
				info->second.unsupportedStageIOFeatures |= stageIOFeatureBit(feature);
				if (feature == StageIOFeature::StencilExport) info->second.writesStencilUnsupported = true;
			}
		}
	};
	markSeparateStageIO(StageIOFeature::StencilExport, !!(_privateDevice->features() & PrivateDevice::Feature::ShaderStencilExport));
	markSeparateStageIO(StageIOFeature::Layer, _privateDevice->shaderOutputLayerEnabled());
	markSeparateStageIO(StageIOFeature::ViewportIndex,
		_privateDevice->shaderOutputViewportIndexEnabled() && _privateDevice->multiViewportEnabled());
	markSeparateStageIO(StageIOFeature::ClipDistance, _privateDevice->shaderClipDistanceEnabled());
	markSeparateStageIO(StageIOFeature::SampleRateShading, _privateDevice->sampleRateShadingEnabled());
	markSeparateStageIO(StageIOFeature::PrimitiveId, _privateDevice->geometryShaderEnabled());
	markSeparateStageIO(StageIOFeature::DrawParameters, _privateDevice->shaderDrawParametersEnabled());
	markSeparateStageIO(StageIOFeature::PostDepthCoverage, !!(_privateDevice->features() & PrivateDevice::Feature::PostDepthCoverage));
	markSeparateStageIO(StageIOFeature::Barycentric, !!(_privateDevice->features() & PrivateDevice::Feature::FragmentShaderBarycentric));
	markSeparateStageIO(StageIOFeature::PixelInterlock, !!(_privateDevice->features() & PrivateDevice::Feature::FragmentShaderPixelInterlock));
	markSeparateStageIO(StageIOFeature::SampleInterlock, !!(_privateDevice->features() & PrivateDevice::Feature::FragmentShaderSampleInterlock));

	removeStageIO(StageIOFeature::Barycentric, !!(_privateDevice->features() & PrivateDevice::Feature::FragmentShaderBarycentric));
	removeStageIO(StageIOFeature::PixelInterlock, !!(_privateDevice->features() & PrivateDevice::Feature::FragmentShaderPixelInterlock));
	removeStageIO(StageIOFeature::SampleInterlock, !!(_privateDevice->features() & PrivateDevice::Feature::FragmentShaderSampleInterlock));

	// Two kinds of functions need a copy of the module for each pipeline: the varyings of a fragment function may have to
	// be renumbered for a vertex function (fragmentModuleLinkedTo), and the spacing and winding of a post-tessellation
	// function are the pipeline's (tessellationEvaluationModule).
	if (_entryPointWords.empty()) {
		for (const auto& [name, funcInfo]: _functionInfos) {
			if (funcInfo.functionType == FunctionType::Fragment || funcInfo.patchType != PatchType::None
				|| (funcInfo.functionType == FunctionType::Vertex && _privateDevice->pullInterpolationUsesCenterW())) {
				const auto* words = reinterpret_cast<const uint32_t*>(data);
				_words.assign(words, words + dataLength / sizeof(uint32_t));
				break;
			}
		}
	}

	// a library with no functions has no module (Device::newLibrary)
	if (dataLength == 0) {
		return;
	}

	_moduleDigest = Sha256::of(data, dataLength);

	const auto recordShaderFeatures = [&](const SpirvScan& scan) {
		for (const auto& [entry, info]: scan.entryPoints) {
			if (info.subgroupOperations) _subgroupOperations.emplace(entry, info.subgroupOperations);
			auto function = _functionInfos.find(entry.second);
			if (function == _functionInfos.end()) continue;
			function->second.usesExplicitInterpolation = info.usesExplicitInterpolation;
			for (const auto& [binding, image]: info.images) {
				constexpr uint32_t r64ui = 40;
				if (image.format == r64ui) function->second.atomic64ImageBindings.insert(binding);
			}
		}
	};
	const auto& features = _privateDevice->shaderCapabilityFeatures();
	auto scanned = _entryPointWords.empty() ? scanSpirv(data, dataLength) : std::nullopt;
	if (scanned) {
		_capabilities = scanned->capabilities;
		recordShaderFeatures(*scanned);
		// Retain the function metadata so pipeline creation can report the missing feature.
		_missingModuleFeature = missingModuleFeature(*scanned, features);
		if (!_missingModuleFeature.empty()) return;
	}

	// which sampler bindings each function compares through (FunctionInfo::comparisonSamplerBindings)
	bool samplers = std::any_of(_functionInfos.begin(), _functionInfos.end(), [](const auto& entry) {
		return std::any_of(entry.second.bindings.begin(), entry.second.bindings.end(), [](const BindingDescriptor& binding) {
			return binding.type == BindingType::Sampler;
		});
	});
	if (samplers && _entryPointWords.empty()) {
		auto comparisons = spirvComparisonSamplers(reinterpret_cast<const uint32_t*>(data), dataLength / sizeof(uint32_t));
		for (auto& [name, funcInfo]: _functionInfos) {
			auto found = comparisons.find(name);
			for (const auto& binding: funcInfo.bindings) {
				if (binding.type != BindingType::Sampler) {
					continue;
				}
				if (found == comparisons.end() || !found->second) {
					funcInfo.comparisonSamplersUntraced = true;
				} else if (found->second->count(static_cast<uint32_t>(binding.internalIndex)) != 0) {
					funcInfo.comparisonSamplerBindings.insert(binding.internalIndex);
				}
			}
		}
	}

	if (_entryPointWords.empty()) {
		VkShaderModuleCreateInfo createInfo {};
		createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		createInfo.codeSize = dataLength;
		createInfo.pCode = reinterpret_cast<const uint32_t*>(data);

		if (DynamicVK::vkCreateShaderModule(_privateDevice->device(), &createInfo, nullptr, &_shaderModule) != VK_SUCCESS) {
			throw std::runtime_error("Vulkan rejected the SPIR-V shader module");
		}
	}

	// the image type of each texture binding, which tells which of several arguments at one texture index a texture can be
	bool hasTextures = false;
	for (const auto& [name, funcInfo]: _functionInfos) {
		for (const auto& binding: funcInfo.bindings) {
			hasTextures = hasTextures || binding.type == BindingType::Texture;
		}
	}
	if (hasTextures && scanned && _entryPointWords.empty()) {
		auto shapes = spirvImageShapes(*scanned);
		for (auto& [name, funcInfo]: _functionInfos) {
			auto entry = shapes.find(name);
			if (entry == shapes.end()) {
				continue;
			}
			for (const auto& binding: funcInfo.bindings) {
				auto shape = binding.type == BindingType::Texture ? entry->second.find(static_cast<uint32_t>(binding.internalIndex)) : entry->second.end();
				if (shape != entry->second.end()) {
					funcInfo.imageShapes[binding.internalIndex] = shape->second;
				}
			}
		}
	}

	for (auto& [name, words]: _entryPointWords) {
		if (metalTextureLodQueries && mayQueryImageLod(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(uint32_t))) {
			rewriteMetalLodQueries(words, _functionInfos);
		}
		const auto stage = _functionInfos.at(name).functionType;
		if (stage != FunctionType::Object && stage != FunctionType::Mesh) {
			removeUnusedMeshShading(words);
		}
		const auto size = words.size() * sizeof(uint32_t);
		auto& module = _entryPointModuleInfo[name];
		module.digest = Sha256::of(words.data(), size);
		auto entryScan = scanSpirv(words.data(), size);
		if (!entryScan) continue;
		module.capabilities = entryScan->capabilities;
		recordShaderFeatures(*entryScan);
		module.missingFeature = missingModuleFeature(*entryScan, features);
		auto& function = _functionInfos.at(name);
		if (std::any_of(function.bindings.begin(), function.bindings.end(), [](const auto& binding) {
			return binding.type == BindingType::Sampler;
		})) {
			auto comparisons = spirvComparisonSamplers(words.data(), words.size());
			auto found = comparisons.find(name);
			function.comparisonSamplersUntraced = found == comparisons.end() || !found->second;
			function.comparisonSamplerBindings.clear();
			if (!function.comparisonSamplersUntraced) {
				function.comparisonSamplerBindings.insert(found->second->begin(), found->second->end());
			}
		}
		if (std::any_of(function.bindings.begin(), function.bindings.end(), [](const auto& binding) {
			return binding.type == BindingType::Texture;
		})) {
			auto shapes = spirvImageShapes(*entryScan);
			function.imageShapes.clear();
			if (auto found = shapes.find(name); found != shapes.end()) {
				for (const auto& [binding, shape]: found->second) {
					function.imageShapes.emplace(binding, shape);
				}
			}
		}
	}

	// create sampler states for embedded samplers
	for (auto& [name, funcInfo]: _functionInfos) {
		for (const auto& embeddedSampler: funcInfo.embeddedSamplers) {
			SamplerDescriptor descriptor {};

			auto translateAddressMode = [](EmbeddedSamplerDescriptor::AddressMode irAddrMode) {
				switch (irAddrMode) {
					case EmbeddedSamplerDescriptor::AddressMode::ClampToZero:
						return SamplerAddressMode::ClampToZero;
					case EmbeddedSamplerDescriptor::AddressMode::ClampToEdge:
						return SamplerAddressMode::ClampToEdge;
					case EmbeddedSamplerDescriptor::AddressMode::Repeat:
						return SamplerAddressMode::Repeat;
					case EmbeddedSamplerDescriptor::AddressMode::MirrorRepeat:
						return SamplerAddressMode::MirrorRepeat;
					case EmbeddedSamplerDescriptor::AddressMode::ClampToBorderColor:
						return SamplerAddressMode::ClampToBorderColor;
					default:
						return SamplerAddressMode::ClampToEdge;
				}
			};

			auto translateFilter = [](EmbeddedSamplerDescriptor::Filter irFilter) {
				switch (irFilter) {
					case EmbeddedSamplerDescriptor::Filter::Nearest:
						return SamplerMinMagFilter::Nearest;
					case EmbeddedSamplerDescriptor::Filter::Linear:
						return SamplerMinMagFilter::Linear;
					default:
						return SamplerMinMagFilter::Nearest;
				}
			};

			auto translateMipFilter = [](EmbeddedSamplerDescriptor::MipFilter irMipFilter) {
				switch (irMipFilter) {
					case EmbeddedSamplerDescriptor::MipFilter::None:
						return SamplerMipFilter::NotMipmapped;
					case EmbeddedSamplerDescriptor::MipFilter::Nearest:
						return SamplerMipFilter::Nearest;
					case EmbeddedSamplerDescriptor::MipFilter::Linear:
						return SamplerMipFilter::Linear;
					default:
						return SamplerMipFilter::NotMipmapped;
				}
			};

			auto translateBorderColor = [](EmbeddedSamplerDescriptor::BorderColor irBorderColor) {
				switch (irBorderColor) {
					case EmbeddedSamplerDescriptor::BorderColor::TransparentBlack:
						return SamplerBorderColor::TransparentBlack;
					case EmbeddedSamplerDescriptor::BorderColor::OpaqueBlack:
						return SamplerBorderColor::OpaqueBlack;
					case EmbeddedSamplerDescriptor::BorderColor::OpaqueWhite:
						return SamplerBorderColor::OpaqueWhite;
					default:
						return SamplerBorderColor::TransparentBlack;
				}
			};

			auto translateCompareFunction = [](EmbeddedSamplerDescriptor::CompareFunction irCompareFunction) {
				switch (irCompareFunction) {
					case EmbeddedSamplerDescriptor::CompareFunction::None:
						return CompareFunction::Never;
					case EmbeddedSamplerDescriptor::CompareFunction::Less:
						return CompareFunction::Less;
					case EmbeddedSamplerDescriptor::CompareFunction::LessEqual:
						return CompareFunction::LessEqual;
					case EmbeddedSamplerDescriptor::CompareFunction::Greater:
						return CompareFunction::Greater;
					case EmbeddedSamplerDescriptor::CompareFunction::GreaterEqual:
						return CompareFunction::GreaterEqual;
					case EmbeddedSamplerDescriptor::CompareFunction::Equal:
						return CompareFunction::Equal;
					case EmbeddedSamplerDescriptor::CompareFunction::NotEqual:
						return CompareFunction::NotEqual;
					case EmbeddedSamplerDescriptor::CompareFunction::Always:
						return CompareFunction::Always;
					case EmbeddedSamplerDescriptor::CompareFunction::Never:
						return CompareFunction::Never;
					default:
						return CompareFunction::Never;
				}
			};

			descriptor.minFilter = translateFilter(embeddedSampler.minificationFilter);
			descriptor.magFilter = translateFilter(embeddedSampler.magnificationFilter);
			descriptor.mipFilter = translateMipFilter(embeddedSampler.mipmapFilter);
			descriptor.maxAnisotropy = embeddedSampler.anisotropyLevel;
			descriptor.sAddressMode = translateAddressMode(embeddedSampler.widthAddressMode);
			descriptor.tAddressMode = translateAddressMode(embeddedSampler.heightAddressMode);
			descriptor.rAddressMode = translateAddressMode(embeddedSampler.depthAddressMode);
			descriptor.borderColor = translateBorderColor(embeddedSampler.borderColor);
			descriptor.normalizedCoordinates = embeddedSampler.usesNormalizedCoordinates;
			descriptor.lodMinClamp = embeddedSampler.lodMin;
			descriptor.lodMaxClamp = embeddedSampler.lodMax;
			descriptor.supportArgumentBuffers = false;
			descriptor.compareFunction = translateCompareFunction(embeddedSampler.compareFunction);

			funcInfo.embeddedSamplerStates.push_back(_privateDevice->newSamplerState(descriptor));
		}
	}
};

Indium::PrivateLibrary::~PrivateLibrary() {
	for (auto& [key, module]: _linkedModules) {
		DynamicVK::vkDestroyShaderModule(_privateDevice->device(), module, nullptr);
	}
	for (auto& [key, module]: _tessellationModules) {
		DynamicVK::vkDestroyShaderModule(_privateDevice->device(), module, nullptr);
	}
	DynamicVK::vkDestroyShaderModule(_privateDevice->device(), _shaderModule, nullptr);
};

VkShaderModule Indium::PrivateLibrary::tessellationEvaluationModule(const std::string& entry,
	TessellationPartitionMode partitionMode, Winding winding) {
	const auto key = std::make_tuple(entry, partitionMode, winding);
	std::lock_guard lock(_linkedMutex);
	if (auto found = _tessellationModules.find(key); found != _tessellationModules.end()) {
		return found->second;
	}

	std::vector<uint32_t> words = this->words(entry);
	uint32_t function = 0;
	for (size_t at = 5; at < words.size();) {
		const uint32_t count = words[at] >> 16;
		const uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > words.size()) return VK_NULL_HANDLE;
		if (opcode == 15 && count >= 4 && words[at + 1] == 2) {
			size_t nameEnd = 0;
			std::string name;
			if (readSpirvLiteralString(words, at + 3, at + count, name, nameEnd) && name == entry) {
				function = words[at + 2];
			}
		}
		at += count;
	}
	if (!function) return VK_NULL_HANDLE;

	const uint32_t spacing = partitionMode == TessellationPartitionMode::FractionalOdd ? 3
		: partitionMode == TessellationPartitionMode::FractionalEven ? 2 : 1;
	// Metal's render-target coordinates have the opposite vertical direction to a Vulkan tessellation domain.
	const uint32_t order = winding == Winding::CounterClockwise ? 4 : 5;
	for (size_t at = 5; at < words.size();) {
		const uint32_t count = words[at] >> 16;
		const uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > words.size()) return VK_NULL_HANDLE;
		if (opcode == 16 && count >= 3 && words[at + 1] == function) {
			if (words[at + 2] >= 1 && words[at + 2] <= 3) words[at + 2] = spacing;
			if (words[at + 2] == 4 || words[at + 2] == 5) words[at + 2] = order;
		}
		at += count;
	}

	VkShaderModuleCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = words.size() * sizeof(uint32_t);
	info.pCode = words.data();
	VkShaderModule module = VK_NULL_HANDLE;
	if (DynamicVK::vkCreateShaderModule(_privateDevice->device(), &info, nullptr, &module) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	_tessellationModules.emplace(key, module);
	return module;
}

const Indium::Sha256Digest& Indium::PrivateLibrary::moduleDigest(const std::string& entry) const {
	auto found = _entryPointModuleInfo.find(entry);
	return found == _entryPointModuleInfo.end() ? _moduleDigest : found->second.digest;
}

const std::set<uint32_t>& Indium::PrivateLibrary::capabilities(const std::string& entry) const {
	auto found = _entryPointModuleInfo.find(entry);
	return found == _entryPointModuleInfo.end() ? _capabilities : found->second.capabilities;
}

const std::vector<uint32_t>& Indium::PrivateLibrary::words(const std::string& entry) const {
	auto found = _entryPointWords.find(entry);
	return found == _entryPointWords.end() ? _words : found->second;
}

namespace {
	constexpr uint32_t spirvOpEntryPoint = 15;
	constexpr uint32_t spirvOpVariable = 59;
	constexpr uint32_t spirvOpDecorate = 71;
	constexpr uint32_t spirvDecorationLocation = 30;
	constexpr uint32_t spirvCapabilityMeshShadingEXT = Indium::SpirvCapability::MeshShadingEXT;
	constexpr uint32_t spirvDecorationIndex = 32;
	constexpr uint32_t spirvDecorationDescriptorSet = 34;
	constexpr uint32_t spirvStorageClassInput = 1;
	constexpr size_t spirvHeaderWords = 5;

	constexpr uint32_t spirvOpFunction = 54;
	constexpr uint32_t spirvOpFunctionParameter = 55;
	constexpr uint32_t spirvOpFunctionEnd = 56;
	constexpr uint32_t spirvOpFunctionCall = 57;
	constexpr uint32_t spirvOpLoad = 61;
	constexpr uint32_t spirvOpAccessChain = 65;
	constexpr uint32_t spirvOpInBoundsAccessChain = 66;
	constexpr uint32_t spirvOpCopyObject = 83;
	constexpr uint32_t spirvOpSampledImage = 86;
	constexpr uint32_t spirvDecorationBinding = 33;

	/** Declares the capability and the extension of mesh shading in a well-formed module that lacks them. */
	void requireMeshShading(std::vector<uint32_t>& words) {
		constexpr uint32_t opExtension = 10, opCapability = 17;
		static const char name[] = "SPV_EXT_mesh_shader";
		std::vector<uint32_t> nameWords(sizeof(name) / sizeof(uint32_t) + (sizeof(name) % sizeof(uint32_t) != 0));
		memcpy(nameWords.data(), name, sizeof(name));

		// capabilities come first in a module, then the extensions
		bool capability = false, extension = false;
		size_t at = spirvHeaderWords;
		size_t afterCapabilities = at;
		while (at < words.size()) {
			const uint32_t count = words[at] >> 16, opcode = words[at] & 0xffff;
			if (opcode == opCapability) {
				capability = capability || words[at + 1] == spirvCapabilityMeshShadingEXT;
				afterCapabilities = at + count;
			} else if (opcode == opExtension) {
				extension = extension || (count == nameWords.size() + 1
					&& std::equal(nameWords.begin(), nameWords.end(), words.begin() + at + 1));
			} else {
				break;
			}
			at += count;
		}

		std::vector<uint32_t> added;
		if (!capability) added.insert(added.end(), { (2u << 16) | opCapability, spirvCapabilityMeshShadingEXT });
		if (!extension) {
			added.push_back(static_cast<uint32_t>((nameWords.size() + 1) << 16) | opExtension);
			added.insert(added.end(), nameWords.begin(), nameWords.end());
		}
		words.insert(words.begin() + afterCapabilities, added.begin(), added.end());
	}

	/** Decorates the wanted inputs, and no others, as per primitive; declares what the decoration needs. */
	bool setPerPrimitiveInputs(std::vector<uint32_t>& words, const std::unordered_map<uint32_t, bool>& wanted) {
		std::unordered_set<uint32_t> present;
		std::vector<uint32_t> result(words.begin(), words.begin() + std::min(words.size(), spirvHeaderWords));
		bool inserted = false;
		for (size_t at = spirvHeaderWords; at < words.size();) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (count == 0 || at + count > words.size()) return false;
			if (!inserted && opcode >= 19 && opcode <= 39) {
				for (const auto& [variable, perPrimitive]: wanted) {
					if (perPrimitive && present.count(variable) == 0) {
						result.insert(result.end(), { (3u << 16) | spirvOpDecorate, variable,
							spirvDecorationPerPrimitiveEXT });
					}
				}
				inserted = true;
			}
			if (opcode == spirvOpDecorate && count == 3 && words[at + 2] == spirvDecorationPerPrimitiveEXT) {
				auto found = wanted.find(words[at + 1]);
				if (found != wanted.end()) {
					if (found->second) {
						present.insert(words[at + 1]);
						result.insert(result.end(), words.begin() + at, words.begin() + at + count);
					}
					at += count;
					continue;
				}
			}
			result.insert(result.end(), words.begin() + at, words.begin() + at + count);
			at += count;
		}
		if (!inserted && std::any_of(wanted.begin(), wanted.end(), [](const auto& item) { return item.second; })) {
			return false;
		}
		words = std::move(result);
		if (std::any_of(wanted.begin(), wanted.end(), [](const auto& item) { return item.second; })) {
			requireMeshShading(words);
		}
		return true;
	}

	bool remapDescriptorSets(std::vector<uint32_t>& words, uint32_t oldOwnSet, uint32_t ownSet, uint32_t heapSet) {
		for (size_t at = spirvHeaderWords; at < words.size();) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (count == 0 || at + count > words.size()) {
				return false;
			}
			if (opcode == spirvOpDecorate && count == 4 && words[at + 2] == spirvDecorationDescriptorSet) {
				if (words[at + 3] == oldOwnSet) {
					words[at + 3] = ownSet;
				} else if (words[at + 3] == Iridium::resourceHeapSet) {
					words[at + 3] = heapSet;
				}
			}
			at += count;
		}
		return true;
	}

	// The opcodes that sample or gather with a depth comparison. Each has its sampled image as its third operand.
	bool spirvIsDrefOp(uint32_t opcode) {
		switch (opcode) {
			case 89: // OpImageSampleDrefImplicitLod
			case 90: // OpImageSampleDrefExplicitLod
			case 93: // OpImageSampleProjDrefImplicitLod
			case 94: // OpImageSampleProjDrefExplicitLod
			case 97: // OpImageDrefGather
			case 307: // OpImageSparseSampleDrefImplicitLod
			case 308: // OpImageSparseSampleDrefExplicitLod
			case 311: // OpImageSparseSampleProjDrefImplicitLod
			case 312: // OpImageSparseSampleProjDrefExplicitLod
			case 315: // OpImageSparseDrefGather
				return true;
			default:
				return false;
		}
	};

	std::string spirvLiteralString(const std::vector<uint32_t>& words, size_t first, size_t limit, size_t& end);

	// For each entry point of a module, by name, the Binding of every sampler a depth comparison goes through in it or
	// in a function it calls. A sampler is followed back to its variable through loads, access chains, copies, and
	// from a function parameter to the arguments the entry point's calls pass for it. std::nullopt for an entry point
	// with a comparison whose sampler cannot be followed back to a variable that way (through an OpPhi, say).
	std::unordered_map<std::string, std::optional<std::set<uint32_t>>> spirvComparisonSamplers(const uint32_t* data, size_t wordCount) {
		std::unordered_map<std::string, std::optional<std::set<uint32_t>>> result;
		if (wordCount < spirvHeaderWords) {
			return result;
		}
		std::vector<uint32_t> words(data, data + wordCount);

		struct Call {
			uint32_t callee;
			std::vector<uint32_t> arguments;
		};
		struct FunctionUse {
			std::vector<uint32_t> comparedImages;
			std::vector<Call> calls;
		};
		std::unordered_map<std::string, uint32_t> entryPoints;
		std::unordered_map<uint32_t, uint32_t> bindings;
		std::unordered_map<uint32_t, uint32_t> sources; // the value or pointer an id was loaded or derived from
		std::unordered_map<uint32_t, uint32_t> sampledSamplers; // OpSampledImage result -> its sampler
		std::unordered_map<uint32_t, std::pair<uint32_t, size_t>> parameters; // parameter -> its function, position
		std::unordered_set<uint32_t> variables;
		std::unordered_map<uint32_t, FunctionUse> functions;
		uint32_t currentID = 0;
		size_t parameterCount = 0;
		FunctionUse* current = nullptr;

		for (size_t at = spirvHeaderWords; at < words.size();) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (count == 0 || at + count > words.size()) {
				return {};
			}
			if (opcode == spirvOpEntryPoint && count >= 4) {
				size_t nameEnd = 0;
				entryPoints[spirvLiteralString(words, at + 3, at + count, nameEnd)] = words[at + 2];
			} else if (opcode == spirvOpDecorate && count == 4 && words[at + 2] == spirvDecorationBinding) {
				bindings[words[at + 1]] = words[at + 3];
			} else if (opcode == spirvOpVariable && count >= 4) {
				variables.insert(words[at + 2]);
			} else if (opcode == spirvOpFunction && count >= 3) {
				currentID = words[at + 2];
				current = &functions[currentID];
				parameterCount = 0;
			} else if (opcode == spirvOpFunctionParameter && count >= 3 && current) {
				parameters[words[at + 2]] = { currentID, parameterCount++ };
			} else if (opcode == spirvOpFunctionEnd) {
				current = nullptr;
			} else if (opcode == spirvOpFunctionCall && count >= 4 && current) {
				current->calls.push_back(Call { words[at + 3], std::vector<uint32_t>(words.begin() + at + 4, words.begin() + at + count) });
			} else if ((opcode == spirvOpLoad || opcode == spirvOpAccessChain || opcode == spirvOpInBoundsAccessChain
				|| opcode == spirvOpCopyObject) && count >= 4) {
				sources[words[at + 2]] = words[at + 3];
			} else if (opcode == spirvOpSampledImage && count == 5) {
				sampledSamplers[words[at + 2]] = words[at + 4];
			} else if (spirvIsDrefOp(opcode) && count >= 5 && current) {
				current->comparedImages.push_back(words[at + 3]);
			}
			at += count;
		}

		for (const auto& [name, entry]: entryPoints) {
			// the functions this entry point runs
			std::set<uint32_t> reachable;
			std::vector<uint32_t> pending { entry };
			while (!pending.empty()) {
				uint32_t function = pending.back();
				pending.pop_back();
				auto use = functions.find(function);
				if (!reachable.insert(function).second || use == functions.end()) {
					continue;
				}
				for (const auto& call: use->second.calls) {
					pending.push_back(call.callee);
				}
			}

			// adds the Bindings of the variables `id` can come from in this entry point; false if one path leads elsewhere
			std::set<uint32_t> samplerBindings;
			auto trace = [&](uint32_t id) {
				std::set<uint32_t> seen;
				std::vector<uint32_t> ids { id };
				while (!ids.empty()) {
					uint32_t at = ids.back();
					ids.pop_back();
					if (!seen.insert(at).second) {
						continue;
					}
					if (variables.count(at) != 0) {
						auto binding = bindings.find(at);
						if (binding == bindings.end()) {
							return false;
						}
						samplerBindings.insert(binding->second);
					} else if (auto source = sources.find(at); source != sources.end()) {
						ids.push_back(source->second);
					} else if (auto parameter = parameters.find(at); parameter != parameters.end()) {
						auto [callee, position] = parameter->second;
						for (uint32_t caller: reachable) {
							auto use = functions.find(caller);
							if (use == functions.end()) {
								continue;
							}
							for (const auto& call: use->second.calls) {
								if (call.callee != callee) {
									continue;
								}
								if (position >= call.arguments.size()) {
									return false;
								}
								ids.push_back(call.arguments[position]);
							}
						}
					} else {
						return false;
					}
				}
				return true;
			};

			bool traced = true;
			for (uint32_t function: reachable) {
				auto use = functions.find(function);
				if (use == functions.end()) {
					continue;
				}
				for (uint32_t image: use->second.comparedImages) {
					// the sampled image, through any copies of it, back to the OpSampledImage that made it
					uint32_t sampled = image;
					for (int step = 0; step < 16 && sampledSamplers.count(sampled) == 0 && sources.count(sampled) != 0; ++step) {
						sampled = sources[sampled];
					}
					auto sampler = sampledSamplers.find(sampled);
					if (sampler == sampledSamplers.end() || !trace(sampler->second)) {
						traced = false;
					}
				}
			}
			result[name] = traced ? std::optional<std::set<uint32_t>>(std::move(samplerBindings)) : std::nullopt;
		}
		return result;
	};

	// The words of a literal string operand, from `first`, as a std::string; `end` is set past its last word.
	std::string spirvLiteralString(const std::vector<uint32_t>& words, size_t first, size_t limit, size_t& end) {
		std::string text;
		Indium::readSpirvLiteralString(words, first, limit, text, end);
		return text;
	}
};

namespace {
	// The image type of each variable with a Binding that an entry point lists in its interface, by the entry point's name
	// and the binding number (see scanSpirv). A binding two entry points of one name declare with different image types
	// is left out.
	ImageShapes spirvImageShapes(const Indium::SpirvScan& scan) {
		ImageShapes result;
		std::set<std::pair<std::string, uint32_t>> conflicting;
		for (const auto& [key, entry]: scan.entryPoints) {
			auto& shapes = result[key.second];
			for (const auto& [binding, image]: entry.images) {
				Indium::ImageShape shape { image.dim, image.arrayed, image.multisampled };
				auto [known, inserted] = shapes.emplace(binding, shape);
				if (!inserted && (known->second.dim != shape.dim || known->second.arrayed != shape.arrayed || known->second.multisampled != shape.multisampled)) {
					conflicting.emplace(key.second, binding);
				}
			}
		}
		for (const auto& [name, binding]: conflicting) {
			result[name].erase(binding);
		}
		return result;
	}
};

bool Indium::textureFitsBinding(const FunctionInfo& info, const BindingDescriptor& binding, const Texture& texture) {
	auto declared = info.imageShapes.find(binding.internalIndex);
	if (binding.texelBuffer || declared == info.imageShapes.end()) {
		return true;
	}

	// the image type each texture type is bound as (SPIR-V Dim: 0 is 1D, 1 is 2D, 2 is 3D, 3 is Cube)
	constexpr uint32_t dim1D = 0, dim2D = 1, dim3D = 2, dimCube = 3;
	// a binding that fetches from a cube reads the 2D array of its faces (PrivateTexture::fetchImageView)
	bool fetch = binding.textureAccessType == TextureAccessType::Fetch;
	ImageShape expected;
	switch (texture.textureType()) {
		case TextureType::e1D:                 expected = { dim1D, false, false }; break;
		case TextureType::e1DArray:            expected = { dim1D, true, false }; break;
		case TextureType::e2D:                 expected = { dim2D, false, false }; break;
		case TextureType::e2DArray:            expected = { dim2D, true, false }; break;
		case TextureType::e2DMultisample:      expected = { dim2D, false, true }; break;
		case TextureType::e2DMultisampleArray: expected = { dim2D, true, true }; break;
		case TextureType::eCube:               expected = fetch ? ImageShape { dim2D, true, false } : ImageShape { dimCube, false, false }; break;
		case TextureType::eCubeArray:          expected = fetch ? ImageShape { dim2D, true, false } : ImageShape { dimCube, true, false }; break;
		case TextureType::e3D:                 expected = { dim3D, false, false }; break;
		case TextureType::eTextureBuffer:      return true;
	}
	const auto& shape = declared->second;
	return shape.dim == expected.dim && shape.arrayed == expected.arrayed && shape.multisampled == expected.multisampled;
};

namespace {
	uint32_t floatBits(float value) {
		uint32_t bits;
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}
}

bool Indium::clampFragmentOutputs(std::vector<uint32_t>& words, const std::string& entry, const std::vector<Indium::OutputClamp>& clamps) {
		constexpr uint32_t opExtInstImport = 11, opMemoryModel = 14, opExecutionMode = 16, opTypeVoid = 19, opTypeFloat = 22, opTypeVector = 23,
			opTypeFunction = 33, opTypePointer = 32, opConstant = 43, opConstantComposite = 44, opFunction = 54, opFunctionEnd = 56, opFunctionCall = 57,
			opLoad = 61, opStore = 62, opExtInst = 12, opVectorShuffle = 79, opLabel = 248, opReturn = 253, opExecutionModeId = 331;
		constexpr uint32_t storageClassOutput = 3, glslFClamp = 43;

		uint32_t entryFunction = 0;
		std::set<uint32_t> interfaceIDs;
		std::map<uint32_t, uint32_t> locationOf, indexOf, pointerTarget, variablePointer;
		std::map<uint32_t, std::pair<uint32_t, uint32_t>> vectors;
		std::set<uint32_t> float32;
		uint32_t glsl = 0, voidType = 0, voidFunction = 0;
		size_t memoryModelAt = 0, firstFunctionAt = 0;

		for (size_t at = spirvHeaderWords; at < words.size();) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (count == 0 || at + count > words.size()) {
				return false;
			}
			switch (opcode) {
				case spirvOpEntryPoint: {
					size_t nameEnd = 0;
					if (count >= 4 && spirvLiteralString(words, at + 3, at + count, nameEnd) == entry) {
						entryFunction = words[at + 2];
						for (size_t i = nameEnd; i < at + count; ++i) {
							interfaceIDs.insert(words[i]);
						}
					}
					break;
				}
				case opExtInstImport: {
					size_t end = 0;
					if (spirvLiteralString(words, at + 2, at + count, end) == "GLSL.std.450") {
						glsl = words[at + 1];
					}
					break;
				}
				case opMemoryModel: memoryModelAt = at; break;
				case opTypeVoid: voidType = words[at + 1]; break;
				case opTypeFloat: if (count >= 3 && words[at + 2] == 32) { float32.insert(words[at + 1]); } break;
				case opTypeVector: if (count == 4) { vectors[words[at + 1]] = { words[at + 2], words[at + 3] }; } break;
				case opTypePointer: if (count == 4 && words[at + 2] == storageClassOutput) { pointerTarget[words[at + 1]] = words[at + 3]; } break;
				case opTypeFunction: if (count == 3 && voidType != 0 && words[at + 2] == voidType) { voidFunction = words[at + 1]; } break;
				case spirvOpVariable: if (count >= 4 && words[at + 3] == storageClassOutput) { variablePointer[words[at + 2]] = words[at + 1]; } break;
				case spirvOpDecorate:
					if (count == 4 && words[at + 2] == spirvDecorationLocation) {
						locationOf[words[at + 1]] = words[at + 3];
					} else if (count == 4 && words[at + 2] == spirvDecorationIndex) {
						indexOf[words[at + 1]] = words[at + 3];
					}
					break;
				case opFunction: if (firstFunctionAt == 0) { firstFunctionAt = at; } break;
				default: break;
			}
			at += count;
		}
		if (entryFunction == 0 || memoryModelAt == 0 || firstFunctionAt == 0) {
			return false;
		}

		struct Target { uint32_t variable, type; const Indium::OutputClamp* clamp; };
		std::vector<Target> targets;
		for (const auto& [variable, pointer]: variablePointer) {
			auto location = locationOf.find(variable);
			auto target = pointerTarget.find(pointer);
			auto index = indexOf.find(variable);
			// Only the primary color output (Index 0, or undecorated which defaults to 0) writes or blends
			// into the attachment; a dual-source secondary output (Index != 0) is a blend factor.
			if (location == locationOf.end() || target == pointerTarget.end() || interfaceIDs.count(variable) == 0
				|| (index != indexOf.end() && index->second != 0)) {
				continue;
			}
			auto vector = vectors.find(target->second);
			if (vector == vectors.end() || vector->second.second != 4 || float32.count(vector->second.first) == 0) {
				for (const auto& clamp: clamps) {
					if (clamp.alphaToRed && clamp.location == location->second) {
						// the alpha would not reach the red of the R8 image, and the attachment would hold the wrong byte
						throw std::runtime_error("The fragment function's output " + std::to_string(clamp.location) + " is not a vec4 of 32-bit floats, which an A8Unorm attachment stored as R8 needs");
					}
				}
				continue;
			}
			for (const auto& clamp: clamps) {
				if (clamp.location == location->second) {
					targets.push_back({ variable, target->second, &clamp });
				}
			}
		}
		if (targets.empty()) {
			return true;
		}

		uint32_t bound = words[3];
		std::vector<uint32_t> importWords, globals, function;
		auto emit = [](std::vector<uint32_t>& into, uint32_t opcode, std::initializer_list<uint32_t> operands) {
			into.push_back((static_cast<uint32_t>(operands.size()) + 1) << 16 | opcode);
			into.insert(into.end(), operands.begin(), operands.end());
		};
		if (glsl == 0) {
			glsl = bound++;
			const char name[] = "GLSL.std.450";
			importWords.push_back((2 + 4) << 16 | opExtInstImport);
			importWords.push_back(glsl);
			uint32_t packed[4] = {};
			std::memcpy(packed, name, sizeof(name));
			importWords.insert(importWords.end(), packed, packed + 4);
		}
		if (voidType == 0) {
			voidType = bound++;
			emit(globals, opTypeVoid, { voidType });
		}
		if (voidFunction == 0) {
			voidFunction = bound++;
			emit(globals, opTypeFunction, { voidFunction, voidType });
		}

		const uint32_t wrapper = bound++, label = bound++, call = bound++;
		emit(function, opFunction, { voidType, wrapper, 0, voidFunction });
		emit(function, opLabel, { label });
		emit(function, opFunctionCall, { voidType, call, entryFunction });
		for (const auto& target: targets) {
			if (target.clamp->alphaToRed) {
				// (r, g, b, a) -> (a, g, b, a): the stored byte is the alpha, and the alpha stays for the blend factors that name it
				uint32_t loaded = bound++, shuffled = bound++;
				emit(function, opLoad, { target.type, loaded, target.variable });
				emit(function, opVectorShuffle, { target.type, shuffled, loaded, loaded, 3, 1, 2, 3 });
				emit(function, opStore, { target.variable, shuffled });
				continue;
			}
			uint32_t component = vectors[target.type].first;
			uint32_t bounds[2][4];
			for (int side = 0; side < 2; ++side) {
				const auto& values = side == 0 ? target.clamp->low : target.clamp->high;
				for (int i = 0; i < 4; ++i) {
					bounds[side][i] = bound++;
					emit(globals, opConstant, { component, bounds[side][i], floatBits(values[i]) });
				}
			}
			uint32_t low = bound++, high = bound++;
			emit(globals, opConstantComposite, { target.type, low, bounds[0][0], bounds[0][1], bounds[0][2], bounds[0][3] });
			emit(globals, opConstantComposite, { target.type, high, bounds[1][0], bounds[1][1], bounds[1][2], bounds[1][3] });
			uint32_t loaded = bound++, clamped = bound++;
			emit(function, opLoad, { target.type, loaded, target.variable });
			emit(function, opExtInst, { target.type, clamped, glsl, glslFClamp, loaded, low, high });
			emit(function, opStore, { target.variable, clamped });
		}
		emit(function, opReturn, {});
		emit(function, opFunctionEnd, {});

		// the new entry point takes the place of the function in the entry point and its execution modes
		for (size_t at = spirvHeaderWords; at < words.size();) {
			uint32_t count = words[at] >> 16;
			uint32_t opcode = words[at] & 0xffff;
			if (opcode == spirvOpEntryPoint && count >= 4 && words[at + 2] == entryFunction) {
				words[at + 2] = wrapper;
			} else if ((opcode == opExecutionMode || opcode == opExecutionModeId) && count >= 3 && words[at + 1] == entryFunction) {
				words[at + 1] = wrapper;
			}
			at += count;
		}
		words[3] = bound;

		std::vector<uint32_t> result(words.begin(), words.begin() + memoryModelAt);
		result.insert(result.end(), importWords.begin(), importWords.end());
		result.insert(result.end(), words.begin() + memoryModelAt, words.begin() + firstFunctionAt);
		result.insert(result.end(), globals.begin(), globals.end());
		result.insert(result.end(), words.begin() + firstFunctionAt, words.end());
		result.insert(result.end(), function.begin(), function.end());
		words = std::move(result);
		return true;
}

bool Indium::multisampleInputAttachments(std::vector<uint32_t>& words, const std::string& entry) {
	constexpr uint32_t opExecutionMode = 16, opCapability = 17, opTypeInt = 21, opTypeImage = 25, opTypePointer = 32, opFunction = 54, opLoad = 61,
		opImageRead = 98, opExecutionModeId = 331;
	constexpr uint32_t executionModelFragment = 4, capabilitySampleRateShading = 35, dimSubpassData = 6, decorationBuiltIn = 11, decorationFlat = 14,
		builtInSampleId = 18, imageOperandSample = 0x40;

	std::set<uint32_t> interfaceIDs, inputImageTypes, inputImages, sampleIDs;
	std::map<uint32_t, uint32_t> variablePointer, pointerTarget;
	uint32_t entryFunction = 0, int32 = 0;
	bool sampleRate = false;
	size_t firstTypeAt = 0, firstFunctionAt = 0, entryAt = 0, decorationsAt = 0;
	for (size_t at = spirvHeaderWords; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > words.size()) {
			return false;
		}
		switch (opcode) {
			case opCapability: sampleRate = sampleRate || (count == 2 && words[at + 1] == capabilitySampleRateShading); break;
			case spirvOpEntryPoint: {
				size_t nameEnd = 0;
				if (count >= 4 && words[at + 1] == executionModelFragment && spirvLiteralString(words, at + 3, at + count, nameEnd) == entry) {
					entryAt = at;
					entryFunction = words[at + 2];
					interfaceIDs.insert(words.begin() + nameEnd, words.begin() + at + count);
				}
				break;
			}
			case spirvOpDecorate:
				if (decorationsAt == 0) {
					decorationsAt = at;
				}
				if (count == 4 && words[at + 2] == decorationBuiltIn && words[at + 3] == builtInSampleId) {
					sampleIDs.insert(words[at + 1]);
				}
				break;
			case opTypeInt: if (count == 4 && words[at + 2] == 32 && (int32 == 0 || words[at + 3] == 1)) { int32 = words[at + 1]; } break;
			case opTypeImage: if (count >= 9 && words[at + 3] == dimSubpassData) { inputImageTypes.insert(words[at + 1]); } break;
			case opTypePointer: if (count == 4) { pointerTarget[words[at + 1]] = words[at + 3]; } break;
			case spirvOpVariable: if (count >= 4) { variablePointer[words[at + 2]] = words[at + 1]; } break;
			case opFunction: if (firstFunctionAt == 0) { firstFunctionAt = at; } break;
			case opLoad: if (count >= 4 && inputImageTypes.count(words[at + 1]) != 0) { inputImages.insert(words[at + 2]); } break;
			default: break;
		}
		// the types and what else is global come after the last decoration
		if (opcode >= 19 && opcode <= 39 && firstTypeAt == 0) {
			firstTypeAt = at;
		}
		at += count;
	}
	if (entryFunction == 0 || firstFunctionAt == 0 || firstTypeAt == 0 || inputImageTypes.empty()) {
		return false;
	}

	uint32_t bound = words[3];
	std::vector<uint32_t> decorations, globals;
	uint32_t sampleID = 0, sampleType = 0;
	for (auto id: sampleIDs) {
		if (interfaceIDs.count(id) != 0) {
			// a function has one variable for a built-in
			sampleID = id;
			sampleType = pointerTarget[variablePointer[id]];
		}
	}
	const bool newSampleID = sampleID == 0;
	if (newSampleID) {
		if (int32 == 0) {
			int32 = bound++;
			globals.insert(globals.end(), { 4u << 16 | opTypeInt, int32, 32, 1 });
		}
		const uint32_t pointer = bound++;
		sampleID = bound++;
		sampleType = int32;
		globals.insert(globals.end(), { 4u << 16 | opTypePointer, pointer, spirvStorageClassInput, int32 });
		globals.insert(globals.end(), { 4u << 16 | spirvOpVariable, pointer, sampleID, spirvStorageClassInput });
		decorations.insert(decorations.end(), { 4u << 16 | spirvOpDecorate, sampleID, decorationBuiltIn, builtInSampleId });
		decorations.insert(decorations.end(), { 3u << 16 | spirvOpDecorate, sampleID, decorationFlat });
	}

	// The module is used for this entry point alone. The others are left out: their functions may read input attachments
	// too, and their interfaces do not have the sample's variable.
	std::set<uint32_t> otherFunctions;
	std::vector<uint32_t> result(words.begin(), words.begin() + spirvHeaderWords);
	if (!sampleRate) {
		result.insert(result.end(), { 2u << 16 | opCapability, capabilitySampleRateShading });
	}
	for (size_t at = spirvHeaderWords; at < words.size();) {
		const uint32_t count = words[at] >> 16;
		const uint32_t opcode = words[at] & 0xffff;
		const uint32_t* inst = &words[at];
		if (at == firstTypeAt) {
			result.insert(result.end(), decorations.begin(), decorations.end());
		}
		if (at == firstFunctionAt) {
			result.insert(result.end(), globals.begin(), globals.end());
		}
		if (opcode == spirvOpEntryPoint && at != entryAt) {
			if (inst[2] != entryFunction) {
				otherFunctions.insert(inst[2]);
			}
		} else if ((opcode == opExecutionMode || opcode == opExecutionModeId) && otherFunctions.count(inst[1]) != 0) {
			// an execution mode of an entry point that was left out
		} else if (opcode == spirvOpEntryPoint && newSampleID) {
			result.push_back((count + 1) << 16 | opcode);
			result.insert(result.end(), inst + 1, inst + count);
			result.push_back(sampleID);
		} else if (opcode == opTypeImage && inputImageTypes.count(inst[1]) != 0) {
			result.insert(result.end(), inst, inst + count);
			result[result.size() - count + 6] = 1;
		} else if (opcode == opImageRead && count == 5 && inputImages.count(inst[3]) != 0) {
			const uint32_t sample = bound++;
			result.insert(result.end(), { 4u << 16 | opLoad, sampleType, sample, sampleID });
			result.push_back((count + 2) << 16 | opcode);
			result.insert(result.end(), inst + 1, inst + count);
			result.insert(result.end(), { imageOperandSample, sample });
		} else {
			result.insert(result.end(), inst, inst + count);
		}
		at += count;
	}
	result[3] = bound;
	words = std::move(result);
	return true;
}

namespace {

// the Location that fragmentModuleLinkedTo gives an input no vertex output writes
constexpr uint32_t unpairedInput = UINT32_MAX;

// Turns the fragment inputs `variables` into Private variables initialized to zero, without their Location and
// interpolation decorations. Each input is loaded whole (Iridium declares one scalar or vector variable per varying).
// Returns false for a module this cannot rewrite.
bool makeInputsPrivate(std::vector<uint32_t>& words, const std::set<uint32_t>& variables) {
	constexpr uint32_t opTypePointer = 32;
	constexpr uint32_t opConstantNull = 46;
	constexpr uint32_t storageClassPrivate = 6;
	constexpr uint32_t version14 = 0x00010400;
	uint32_t bound = words[3];

	// the Input pointer type of each variable, and the private pointer type and zero made for it
	std::map<uint32_t, uint32_t> pointerOf;
	for (size_t at = spirvHeaderWords; at < words.size();) {
		uint32_t count = words[at] >> 16;
		if (count == 0 || at + count > words.size()) {
			return false;
		}
		if ((words[at] & 0xffff) == spirvOpVariable && count == 4 && variables.count(words[at + 2]) != 0) {
			pointerOf[words[at + 2]] = words[at + 1];
		}
		at += count;
	}
	if (pointerOf.size() != variables.size()) {
		return false;
	}
	struct Replacement { uint32_t privatePointer, zero; };
	std::map<uint32_t, Replacement> byInputPointer;
	for (const auto& [variable, pointer]: pointerOf) {
		if (byInputPointer.count(pointer) == 0) {
			byInputPointer[pointer] = { bound, bound + 1 };
			bound += 2;
		}
	}

	std::vector<uint32_t> result(words.begin(), words.begin() + spirvHeaderWords);
	for (size_t at = spirvHeaderWords; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		const uint32_t* inst = &words[at];
		at += count;
		if (opcode == spirvOpDecorate && count >= 3 && variables.count(inst[1]) != 0) {
			continue;
		}
		if (opcode == spirvOpEntryPoint && words[1] < version14) {
			// before SPIR-V 1.4 the interface lists only Input and Output variables
			size_t nameEnd = 0;
			spirvLiteralString(words, (inst - words.data()) + 3, (inst - words.data()) + count, nameEnd);
			size_t first = nameEnd - (inst - words.data());
			std::vector<uint32_t> kept(inst, inst + first);
			for (size_t i = first; i < count; ++i) {
				if (variables.count(inst[i]) == 0) {
					kept.push_back(inst[i]);
				}
			}
			kept[0] = (static_cast<uint32_t>(kept.size()) << 16) | opcode;
			result.insert(result.end(), kept.begin(), kept.end());
			continue;
		}
		if (opcode == spirvOpVariable && count == 4 && variables.count(inst[2]) != 0) {
			const auto& replacement = byInputPointer[inst[1]];
			result.insert(result.end(), { (5u << 16) | spirvOpVariable, replacement.privatePointer, inst[2], storageClassPrivate, replacement.zero });
			continue;
		}
		result.insert(result.end(), inst, inst + count);
		if (opcode == opTypePointer && count == 4) {
			auto replacement = byInputPointer.find(inst[1]);
			if (replacement != byInputPointer.end()) {
				uint32_t pointee = inst[3];
				result.insert(result.end(), { (4u << 16) | opTypePointer, replacement->second.privatePointer, storageClassPrivate, pointee });
				result.insert(result.end(), { (3u << 16) | opConstantNull, pointee, replacement->second.zero });
			}
		}
	}
	result[3] = bound;
	words = std::move(result);
	return true;
}

}

VkShaderModule Indium::PrivateLibrary::entryPointModule(const std::string& entry) {
	if (_entryPointWords.empty()) return _shaderModule;
	std::lock_guard lock(_linkedMutex);
	auto key = std::make_pair(entry, std::vector<uint32_t> { UINT32_MAX - 1 });
	if (auto existing = _linkedModules.find(key); existing != _linkedModules.end()) return existing->second;
	auto found = _entryPointWords.find(entry);
	if (found == _entryPointWords.end()) return VK_NULL_HANDLE;
	VkShaderModuleCreateInfo createInfo {};
	createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	createInfo.codeSize = found->second.size() * sizeof(uint32_t);
	createInfo.pCode = found->second.data();
	VkShaderModule module = VK_NULL_HANDLE;
	if (DynamicVK::vkCreateShaderModule(_privateDevice->device(), &createInfo, nullptr, &module) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	_linkedModules.emplace(std::move(key), module);
	return module;
}

VkShaderModule Indium::PrivateLibrary::meshPipelineEntryModule(const std::string& entry, uint32_t ownSet, uint32_t heapSet) {
	std::vector<uint32_t> keyWords { UINT32_MAX, ownSet, heapSet };
	std::lock_guard lock(_linkedMutex);
	auto key = std::make_pair(entry, keyWords);
	if (auto existing = _linkedModules.find(key); existing != _linkedModules.end()) {
		return existing->second;
	}

	auto entryWords = _entryPointWords.find(entry);
	if (entryWords == _entryPointWords.end()) return VK_NULL_HANDLE;
	auto words = entryWords->second;
	if (!remapDescriptorSets(words, 0, ownSet, heapSet)) {
		return VK_NULL_HANDLE;
	}

	VkShaderModuleCreateInfo createInfo {};
	createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	createInfo.codeSize = words.size() * sizeof(uint32_t);
	createInfo.pCode = words.data();
	VkShaderModule module = VK_NULL_HANDLE;
	if (DynamicVK::vkCreateShaderModule(_privateDevice->device(), &createInfo, nullptr, &module) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	_linkedModules.emplace(std::move(key), module);
	return module;
}

VkShaderModule Indium::PrivateLibrary::fragmentModuleLinkedTo(const std::string& entry, const std::vector<StageInterfaceField>& vertexOutputs,
	const std::vector<OutputClamp>& clamps, bool multisampleInputs, uint32_t ownSet, uint32_t heapSet, std::vector<uint32_t>* linkedWords) {
	const auto info = _functionInfos.find(entry);
	const bool remapSets = ownSet != 1 || heapSet != Iridium::resourceHeapSet;
	const bool ordinaryMeshInputs = !remapSets && capabilities(entry).count(SpirvCapability::MeshShadingEXT) != 0;
	const auto separate = _entryPointWords.find(entry);
	const std::vector<uint32_t>& sourceWords = separate == _entryPointWords.end() ? _words : separate->second;
	if (info == _functionInfos.end() || (!remapSets && !ordinaryMeshInputs && info->second.stageInterface.empty()
		&& clamps.empty() && !multisampleInputs) || sourceWords.empty()) {
		if (linkedWords) *linkedWords = sourceWords;
		return entryPointModule(entry);
	}
	const auto& inputs = info->second.stageInterface;

	// The Location each input has to have: its partner's. An input that no output has reads an undefined value, as
	// in Metal, but Vulkan does not allow an input that the vertex stage does not write (VUID-RuntimeSpirv-OpEntryPoint-08743),
	// so it becomes a private variable that reads as zero (`unpairedInput`). When the vertex function has no named
	// outputs (it pairs by position), the inputs keep consecutive Locations past those of the outputs, as before.
	uint32_t nextFree = 0;
	for (const auto& output: vertexOutputs) {
		nextFree = std::max(nextFree, output.location + 1);
	}
	std::vector<uint32_t> wanted;
	std::vector<bool> wantedPrimitive;
	bool unchanged = true;
	for (const auto& input: inputs) {
		uint32_t location = 0;
		auto partner = std::find_if(vertexOutputs.begin(), vertexOutputs.end(), [&](const auto& output) {
			return output.name == input.name && output.type == input.type;
		});
		if (partner != vertexOutputs.end()) {
			location = partner->location;
			wantedPrimitive.push_back(partner->perPrimitive);
		} else {
			location = vertexOutputs.empty() ? nextFree++ : unpairedInput;
			wantedPrimitive.push_back(false);
		}
		unchanged = unchanged && location == input.location && wantedPrimitive.back() == input.perPrimitive;
		wanted.push_back(location);
	}
	if (!remapSets && !ordinaryMeshInputs && unchanged && clamps.empty() && !multisampleInputs) {
		if (linkedWords) *linkedWords = sourceWords;
		return entryPointModule(entry);
	}
	for (bool perPrimitive: wantedPrimitive) {
		wanted.push_back(perPrimitive ? 1 : 0);
	}
	for (const auto& clamp: clamps) {
		// the clamps are part of what makes a module different
		wanted.push_back(UINT32_MAX);
		wanted.push_back(clamp.location);
		wanted.push_back(clamp.alphaToRed ? 1 : 0);
		for (auto value: clamp.low) { wanted.push_back(floatBits(value)); }
		for (auto value: clamp.high) { wanted.push_back(floatBits(value)); }
	}

	if (multisampleInputs) {
		wanted.push_back(UINT32_MAX);
		wanted.push_back(UINT32_MAX);
	}
	wanted.push_back(UINT32_MAX);
	wanted.push_back(ownSet);
	wanted.push_back(heapSet);

	std::lock_guard lock(_linkedMutex);
	auto key = std::make_pair(entry, wanted);
	auto existing = _linkedModules.find(key);
	if (existing != _linkedModules.end() && !linkedWords) return existing->second;

	std::vector<uint32_t> words = sourceWords;
	std::set<uint32_t> interfaceIDs;
	std::set<uint32_t> inputVariables;
	for (size_t at = spirvHeaderWords; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > words.size()) {
			return VK_NULL_HANDLE;
		}
		if (opcode == spirvOpEntryPoint && count >= 4) {
			size_t nameEnd = 0;
			auto name = spirvLiteralString(words, at + 3, at + count, nameEnd);
			if (name == entry) {
				for (size_t i = nameEnd; i < at + count; ++i) {
					interfaceIDs.insert(words[i]);
				}
			}
		} else if (opcode == spirvOpVariable && count >= 4 && words[at + 3] == spirvStorageClassInput) {
			inputVariables.insert(words[at + 2]);
		}
		at += count;
	}

	std::set<uint32_t> unpairedVariables;
	std::unordered_map<uint32_t, bool> perPrimitiveInputs;
	if (ordinaryMeshInputs) {
		for (uint32_t variable: interfaceIDs) {
			if (inputVariables.count(variable)) perPrimitiveInputs.emplace(variable, false);
		}
	}
	for (size_t at = spirvHeaderWords; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		if (opcode == spirvOpDecorate && count == 4 && words[at + 2] == spirvDecorationLocation
			&& interfaceIDs.count(words[at + 1]) != 0 && inputVariables.count(words[at + 1]) != 0) {
			for (size_t i = 0; i < inputs.size(); ++i) {
				if (inputs[i].location == words[at + 3]) {
					if (wanted[i] == unpairedInput) {
						unpairedVariables.insert(words[at + 1]);
					} else {
						words[at + 3] = wanted[i];
						perPrimitiveInputs[words[at + 1]] = wantedPrimitive[i];
					}
					break;
				}
			}
		}
		at += count;
	}

	if (!unpairedVariables.empty() || (remapSets && info->second.stageInterface.size() != 0)) {
		// An explicit interpolation instruction must keep its Input pointer.
		constexpr uint32_t opExtInstImport = 11, opExtInst = 12;
		std::unordered_set<uint32_t> glslSets;
		for (size_t at = spirvHeaderWords; at < words.size();) {
			auto count = words[at] >> 16;
			auto opcode = words[at] & 0xffff;
			if (opcode == opExtInstImport && count >= 3) {
				size_t end = 0;
				if (spirvLiteralString(words, at + 2, at + count, end) == "GLSL.std.450") glslSets.insert(words[at + 1]);
			} else if (opcode == opExtInst && count >= 6 && glslSets.count(words[at + 3])
				&& words[at + 4] >= 76 && words[at + 4] <= 78) {
				auto input = words[at + 5];
				if (unpairedVariables.count(input)) {
					throw std::runtime_error("Fragment interpolant has no matching stage output in " + entry);
				}
				if (auto primitive = perPrimitiveInputs.find(input); primitive != perPrimitiveInputs.end() && primitive->second) {
					throw std::runtime_error("Fragment interpolant requires a per-vertex stage output in " + entry);
				}
			}
			at += count;
		}
		if (!unpairedVariables.empty() && !makeInputsPrivate(words, unpairedVariables)) return VK_NULL_HANDLE;
	}
	if (!setPerPrimitiveInputs(words, perPrimitiveInputs)) {
		return VK_NULL_HANDLE;
	}
	if (ordinaryMeshInputs) {
		removeUnusedMeshShading(words);
	}
	if (multisampleInputs && !multisampleInputAttachments(words, entry)) {
		return VK_NULL_HANDLE;
	}
	if (!clamps.empty() && !clampFragmentOutputs(words, entry, clamps)) {
		return VK_NULL_HANDLE;
	}
	if (remapSets && !remapDescriptorSets(words, 1, ownSet, heapSet)) {
		return VK_NULL_HANDLE;
	}

	if (linkedWords) *linkedWords = words;
	if (existing != _linkedModules.end()) return existing->second;

	VkShaderModuleCreateInfo createInfo {};
	createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	createInfo.codeSize = words.size() * sizeof(uint32_t);
	createInfo.pCode = words.data();
	VkShaderModule module = VK_NULL_HANDLE;
	if (DynamicVK::vkCreateShaderModule(_privateDevice->device(), &createInfo, nullptr, &module) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	_linkedModules[key] = module;
	return module;
};

void Indium::PrivateLibrary::requireShaderFeatures(const std::string& entry, VkShaderStageFlagBits stage) const {
	auto fail = [&](const char* feature) {
		throw std::runtime_error("Shader function " + entry + " requires " + feature);
	};
	if (!_missingModuleFeature.empty()) fail(_missingModuleFeature.c_str());
	if (!_entryPointModuleInfo.empty()) {
		auto module = _entryPointModuleInfo.find(entry);
		if (module != _entryPointModuleInfo.end() && !module->second.missingFeature.empty()) fail(module->second.missingFeature.c_str());
	}

	if (_subgroupOperations.empty()) return;
	using Model = Iridium::SPIRV::ExecutionModel;
	Model model;
	const char* stageName;
	switch (stage) {
		case VK_SHADER_STAGE_VERTEX_BIT: model = Model::Vertex; stageName = "vertex"; break;
		case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: model = Model::TessellationEvaluation; stageName = "tessellation evaluation"; break;
		case VK_SHADER_STAGE_FRAGMENT_BIT: model = Model::Fragment; stageName = "fragment"; break;
		case VK_SHADER_STAGE_COMPUTE_BIT: model = Model::GLCompute; stageName = "compute"; break;
		case VK_SHADER_STAGE_TASK_BIT_EXT: model = Model::TaskEXT; stageName = "object"; break;
		case VK_SHADER_STAGE_MESH_BIT_EXT: model = Model::MeshEXT; stageName = "mesh"; break;
		default: return;
	}
	auto operations = _subgroupOperations.find({ static_cast<uint32_t>(model), entry });
	if (operations == _subgroupOperations.end() || !operations->second) return;
	const auto& features = _privateDevice->shaderCapabilityFeatures();
	if (!(features.subgroupStages & stage)) {
		fail((std::string("subgroup supportedStages for ") + stageName).c_str());
	}
	auto missing = operations->second & ~features.subgroupOperations;
	for (const auto& subgroup: subgroupFeatures) {
		if (missing & subgroup.flag) fail(subgroup.name);
	}
	if ((operations->second & VK_SUBGROUP_FEATURE_QUAD_BIT) && stage != VK_SHADER_STAGE_FRAGMENT_BIT
		&& stage != VK_SHADER_STAGE_COMPUTE_BIT && !features.quadOperationsInAllStages) {
		fail("quadOperationsInAllStages");
	}
}

std::vector<std::string> Indium::PrivateLibrary::functionNames() const {
	std::vector<std::string> names;
	for (const auto& [name, info]: _functionInfos) {
		names.push_back(name);
	}
	return names;
};

const char* Indium::PrivateLibrary::missingShaderMemoryFeature(const std::string& entry) const {
	const auto module = _entryPointModuleInfo.find(entry);
	const auto& capabilities = module == _entryPointModuleInfo.end() ? _capabilities : module->second.capabilities;
	const auto& features = _privateDevice->shaderCapabilityFeatures();
	if (const auto* feature = missingVulkanMemoryModel(capabilities, features)) return feature;
	const uint32_t interlock = stageIOFeatureBit(StageIOFeature::PixelInterlock) | stageIOFeatureBit(StageIOFeature::SampleInterlock);
	if (!features.fragmentStoresAndAtomics && (_functionInfos.at(entry).stageIOFeatures & interlock)) {
		return "fragmentStoresAndAtomics";
	}
	return nullptr;
};

static const char* unavailableFunctionFeature(Indium::FunctionType type, const Indium::PrivateDevice& device) {
	if ((type == Indium::FunctionType::Object || type == Indium::FunctionType::Mesh) && !device.meshShaderEnabled()) {
		return "Object and mesh functions need VK_EXT_mesh_shader with taskShader and meshShader";
	}
	return nullptr;
}

std::shared_ptr<Indium::Function> Indium::PrivateLibrary::newFunction(const std::string& name) {
	// Not operator[]: a missing key would default-construct a FunctionInfo and
	// hand back a Function for a name the library does not have, so the caller
	// could never see a null.
	const auto info = _functionInfos.find(name);
	if (info == _functionInfos.end()) {
		return nullptr;
	}
	if (auto feature = missingShaderMemoryFeature(name)) {
		throw std::runtime_error("Shader function " + name + " requires " + feature);
	}
	const auto missing = info->second.unsupportedStageIOFeatures;
	if (missing & stageIOFeatureBit(StageIOFeature::Barycentric)) {
		throw std::runtime_error("fragmentShaderBarycentric (VK_KHR_fragment_shader_barycentric) is not supported");
	}
	if (missing & stageIOFeatureBit(StageIOFeature::PixelInterlock)) {
		throw std::runtime_error("fragmentShaderPixelInterlock (VK_EXT_fragment_shader_interlock) is not supported");
	}
	if (missing & stageIOFeatureBit(StageIOFeature::SampleInterlock)) {
		throw std::runtime_error("fragmentShaderSampleInterlock (VK_EXT_fragment_shader_interlock) is not supported");
	}

	if (auto reason = unavailableFunctionFeature(info->second.functionType, *_privateDevice)) {
		throw std::runtime_error(reason);
	}

	auto function = std::make_shared<PrivateFunction>(shared_from_this(), name, info->second);
	std::string message;
	function->specialize(FunctionConstantValues {}, message);
	return function;
};

std::shared_ptr<Indium::Function> Indium::PrivateLibrary::newFunction(const std::string& name, const FunctionConstantValues& values, std::string* errorMessage) {
	const auto info = _functionInfos.find(name);
	if (info == _functionInfos.end()) {
		return nullptr;
	}
	if (auto feature = missingShaderMemoryFeature(name)) {
		if (errorMessage) *errorMessage = "Shader function " + name + " requires " + feature;
		return nullptr;
	}
	const auto missing = info->second.unsupportedStageIOFeatures;
	if (missing & stageIOFeatureBit(StageIOFeature::Barycentric)) {
		if (errorMessage) *errorMessage = "fragmentShaderBarycentric (VK_KHR_fragment_shader_barycentric) is not supported";
		return nullptr;
	}
	if (missing & stageIOFeatureBit(StageIOFeature::PixelInterlock)) {
		if (errorMessage) *errorMessage = "fragmentShaderPixelInterlock (VK_EXT_fragment_shader_interlock) is not supported";
		return nullptr;
	}
	if (missing & stageIOFeatureBit(StageIOFeature::SampleInterlock)) {
		if (errorMessage) *errorMessage = "fragmentShaderSampleInterlock (VK_EXT_fragment_shader_interlock) is not supported";
		return nullptr;
	}

	if (auto reason = unavailableFunctionFeature(info->second.functionType, *_privateDevice)) {
		if (errorMessage) *errorMessage = reason;
		return nullptr;
	}

	auto function = std::make_shared<PrivateFunction>(shared_from_this(), name, info->second);
	std::string message;
	if (!function->specialize(values, message)) {
		if (errorMessage) {
			*errorMessage = message;
		}
		return nullptr;
	}
	return function;
};
