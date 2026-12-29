#include <indium/compute-pipeline.private.hpp>
#include <indium/device.private.hpp>
#include <indium/function-table.private.hpp>
#include <indium/shader-capabilities.private.hpp>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <indium/dynamic-vk.hpp>

Indium::ComputePipelineState::~ComputePipelineState() {};

std::shared_ptr<Indium::ComputePipelineVariant> Indium::SharedComputePipelines::find(const Sha256Digest& key) {
	std::lock_guard lock(_mutex);
	auto found = _pipelines.find(key);
	return found == _pipelines.end() ? nullptr : found->second.lock();
};

std::shared_ptr<Indium::ComputePipelineVariant> Indium::SharedComputePipelines::insert(const Sha256Digest& key, std::shared_ptr<ComputePipelineVariant> pipeline) {
	std::lock_guard lock(_mutex);
	auto& slot = _pipelines[key];
	if (auto other = slot.lock()) {
		return other;
	}
	slot = pipeline;
	return pipeline;
};

void Indium::SharedComputePipelines::forget(const Sha256Digest& key) {
	std::lock_guard lock(_mutex);
	auto found = _pipelines.find(key);
	// another pipeline may have taken the place already
	if (found != _pipelines.end() && found->second.expired()) {
		_pipelines.erase(found);
	}
};

size_t Indium::SharedComputePipelines::count() {
	std::lock_guard lock(_mutex);
	return _pipelines.size();
};

Indium::ComputePipelineVariant::ComputePipelineVariant(std::shared_ptr<PrivateDevice> device, VkPipeline pipeline, const Sha256Digest& key):
	_privateDevice(device),
	_key(key),
	pipeline(pipeline)
{};

Indium::ComputePipelineVariant::~ComputePipelineVariant() {
	_privateDevice->sharedComputePipelines().forget(_key);
	DynamicVK::vkDestroyPipeline(_privateDevice->device(), pipeline, nullptr);
};

// the width of the SIMD-groups of Apple GPUs, which Metal code relies on
static constexpr uint32_t simdgroupWidth = 32;

Indium::PrivateComputePipelineState::PrivateComputePipelineState(std::shared_ptr<PrivateDevice> device, const ComputePipelineDescriptor& descriptor, bool tileFunction):
	_privateDevice(device),
	_descriptor(descriptor),
	_descriptorSetLayouts(_privateDevice)
{
	if (!_descriptor.computeFunction || _descriptor.computeFunction->functionType() != FunctionType::Kernel) {
		throw std::invalid_argument("The function of a compute pipeline is not a kernel");
	}
	if (!functionInfo().resourceArrayUnavailableReason.empty()) {
		throw std::invalid_argument(functionInfo().resourceArrayUnavailableReason);
	}
	if (functionInfo().implicitImageblock && !tileFunction) {
		throw std::invalid_argument("Tile imageblocks require a tile render pipeline");
	}
	_descriptor.computeFunction = linkPipelineFunction(_privateDevice, _descriptor.computeFunction,
		_descriptor.linkedFunctions, _descriptor.preloadedLibraries);
	auto function = std::dynamic_pointer_cast<PrivateFunction>(_descriptor.computeFunction);
	function->library()->requireShaderFeatures(function->name(), VK_SHADER_STAGE_COMPUTE_BIT);
	if (functionInfo().imageblock || tileFunction) {
		const auto& capabilities = function->library()->capabilities(function->name());
		const auto& features = _privateDevice->shaderCapabilityFeatures();
		if (!missingShaderCapabilities(capabilities, features).empty()) {
			throw std::invalid_argument(formatPipelineCreationFailure(
				tileFunction ? "tile render pipeline" : "explicit imageblock compute pipeline", capabilities, features));
		}
	}

	if (_descriptor.stageInputDescriptor) {
		// TODO
		//
		// Vulkan doesn't support stage-in/vertex-buffer parameters in compute shaders,
		// so we'll have to emulate it by passing the binding info to the shader and
		// having it compute the right addresses on its own
		throw std::runtime_error("TODO: support stage-in parameters in compute shaders");
	}

	VkPhysicalDeviceVulkan13Properties vk13Props {};
	vk13Props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES;
	VkPhysicalDeviceVulkan11Properties vk11Props {};
	vk11Props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
	vk11Props.pNext = &vk13Props;
	VkPhysicalDeviceProperties2 props {};
	props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	props.pNext = &vk11Props;
	DynamicVK::vkGetPhysicalDeviceProperties2(_privateDevice->physicalDevice(), &props);

	// Run at simdgroupWidth where the device can require it for every threadgroup size it allows, up to Metal's 1024 threads.
	// Vulkan 1.3 has subgroupSizeControl, which createLogicalDevice() enables.
	_requireSimdgroupWidth = vk13Props.minSubgroupSize <= simdgroupWidth && simdgroupWidth <= vk13Props.maxSubgroupSize &&
		(vk13Props.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) &&
		uint64_t { simdgroupWidth } * vk13Props.maxComputeWorkgroupSubgroups >= std::min<uint32_t>(props.properties.limits.maxComputeWorkGroupInvocations, 1024);

	// 1024 is Metal's limit
	const size_t deviceLimit = std::min<size_t>(props.properties.limits.maxComputeWorkGroupInvocations, 1024);
	_maxTotalThreadsPerThreadgroup = deviceLimit;
	if (_descriptor.maxTotalThreadsPerThreadgroup) {
		_maxTotalThreadsPerThreadgroup = std::min(_maxTotalThreadsPerThreadgroup, _descriptor.maxTotalThreadsPerThreadgroup);
	}
	if (auto functionLimit = functionInfo().maxTotalThreadsPerThreadgroup) {
		// the Metal Shading Language specification has no pipeline for a kernel that allows more threads than the device
		if (functionLimit > deviceLimit) {
			throw std::invalid_argument("The function allows " + std::to_string(functionLimit) + " threads per threadgroup, more than the device's " + std::to_string(deviceLimit));
		}
		_maxTotalThreadsPerThreadgroup = std::min(_maxTotalThreadsPerThreadgroup, functionLimit);
	}

	// with a required size, that size is the only one a dispatch can use
	const auto& required = _descriptor.requiredThreadsPerThreadgroup;
	if (required.width || required.height || required.depth) {
		const auto& limits = props.properties.limits;
		if (!required.width || !required.height || !required.depth ||
			required.width > limits.maxComputeWorkGroupSize[0] || required.height > limits.maxComputeWorkGroupSize[1] || required.depth > limits.maxComputeWorkGroupSize[2] ||
			required.width * required.height * required.depth > _maxTotalThreadsPerThreadgroup) {
			throw std::invalid_argument("The required threadgroup size " + std::to_string(required.width) + "x" + std::to_string(required.height) + "x" + std::to_string(required.depth) +
				" is not one the pipeline allows: at most " + std::to_string(_maxTotalThreadsPerThreadgroup) + " threads, and at most " +
				std::to_string(limits.maxComputeWorkGroupSize[0]) + "x" + std::to_string(limits.maxComputeWorkGroupSize[1]) + "x" + std::to_string(limits.maxComputeWorkGroupSize[2]));
		}
		_requiredThreadsPerThreadgroup = required;
		_maxTotalThreadsPerThreadgroup = required.width * required.height * required.depth;
	}
	// where the width cannot be required, a SPIR-V 1.5 module, created without a required subgroup size or stage flags,
	// runs at the default size
	_threadExecutionWidth = _requireSimdgroupWidth ? simdgroupWidth : vk11Props.subgroupSize;
	_staticThreadgroupMemoryLength = functionInfo().staticThreadgroupMemoryLength;

	_descriptorSetLayouts.processFunction(std::dynamic_pointer_cast<PrivateFunction>(_descriptor.computeFunction), 0);

	_usesResourceHeap = functionInfo().usesResourceHeap;
	auto setLayouts = pipelineSetLayouts(*_privateDevice, _descriptorSetLayouts.layouts.data(), _descriptorSetLayouts.layouts.size(), _usesResourceHeap);

	VkPipelineLayoutCreateInfo layoutInfo {};
	layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layoutInfo.setLayoutCount = setLayouts.size();
	layoutInfo.pSetLayouts = setLayouts.data();

	// the per-draw texture flags, when the kernel reads them (see FunctionReflection::textureFlags)
	if (auto flags = functionInfo().textureFlags) {
		_pushConstantRange = { VK_SHADER_STAGE_COMPUTE_BIT, flags->pushConstantOffset, flags->pushConstantSize };
		layoutInfo.pushConstantRangeCount = 1;
		layoutInfo.pPushConstantRanges = &_pushConstantRange;
	}

	if (DynamicVK::vkCreatePipelineLayout(_privateDevice->device(), &layoutInfo, nullptr, &_layout) != VK_SUCCESS) {
		// TODO
		abort();
	}
};

Indium::PrivateComputePipelineState::~PrivateComputePipelineState() {
	if (_layout) {
		DynamicVK::vkDestroyPipelineLayout(_privateDevice->device(), _layout, nullptr);
	}
};

size_t Indium::PrivateComputePipelineState::keptPipelineCount() {
	std::lock_guard lock(_variantsMutex);
	return _variants.size();
};

std::shared_ptr<Indium::ComputePipelineVariant> Indium::PrivateComputePipelineState::createPipeline(Size threadsPerThreadgroup, const std::unordered_map<size_t, size_t>& threadgroupMemoryLengths, Size imageblockSize, const std::optional<Size>& gridSize, const Region& stageInRegion) {
	VkPipeline pipeline = VK_NULL_HANDLE;

	auto func = std::dynamic_pointer_cast<PrivateFunction>(_descriptor.computeFunction);
	auto funcName = func->name();

	// SpecIds 0 to 2 are the threadgroup size; the function's own function constants follow
	std::vector<uint32_t> specializationData = { static_cast<uint32_t>(threadsPerThreadgroup.width), static_cast<uint32_t>(threadsPerThreadgroup.height), static_cast<uint32_t>(threadsPerThreadgroup.depth) };
	std::vector<VkSpecializationMapEntry> mapEntries(3);

	for (size_t i = 0; i < mapEntries.size(); ++i) {
		mapEntries[i].constantID = i;
		mapEntries[i].offset = i * sizeof(uint32_t);
		mapEntries[i].size = sizeof(uint32_t);
	}

	size_t threadgroupMemoryLength = _staticThreadgroupMemoryLength;
	for (const auto& argument: func->functionInfo().threadgroupArguments) {
		auto length = threadgroupMemoryLengths.find(argument.index);
		auto value = length == threadgroupMemoryLengths.end() ? 0 : length->second;
		if (value > SIZE_MAX - threadgroupMemoryLength) {
			throw std::invalid_argument("Threadgroup memory length overflows size_t");
		}
		threadgroupMemoryLength += value;
	}

	if (auto imageblock = func->functionInfo().imageblock) {
		if (!imageblockSize.width || !imageblockSize.height || imageblockSize.width > UINT32_MAX || imageblockSize.height > UINT32_MAX ||
			imageblockSize.width > SIZE_MAX / imageblockSize.height ||
			imageblockSize.width * imageblockSize.height > SIZE_MAX / imageblock->sampleLength) {
			throw std::invalid_argument("Imageblock dimensions exceed maxThreadgroupMemoryLength");
		}
		auto imageblockMemoryLength = imageblockSize.width * imageblockSize.height * imageblock->sampleLength;
		if (imageblockMemoryLength > SIZE_MAX - 3) {
			throw std::invalid_argument("Imageblock storage length overflows size_t");
		}
		auto roundedImageblockMemoryLength = (imageblockMemoryLength + 3) & ~size_t { 3 };
		if (roundedImageblockMemoryLength > SIZE_MAX - threadgroupMemoryLength ||
			roundedImageblockMemoryLength + threadgroupMemoryLength > _privateDevice->maxThreadgroupMemoryLength()) {
			throw std::invalid_argument("Imageblock and threadgroup memory exceed maxThreadgroupMemoryLength");
		}
		if (!imageblock->storageElementSize || imageblockMemoryLength > SIZE_MAX - (imageblock->storageElementSize - 1)) {
			throw std::invalid_argument("Imageblock storage length overflows size_t");
		}
		auto imageblockStorageElements = (imageblockMemoryLength + imageblock->storageElementSize - 1)
			/ imageblock->storageElementSize;
		if (imageblockStorageElements > UINT32_MAX) {
			throw std::invalid_argument("Imageblock storage exceeds the specialization constant range");
		}
		const uint32_t values[] = {
			static_cast<uint32_t>(imageblockSize.width),
			static_cast<uint32_t>(imageblockSize.height),
			static_cast<uint32_t>(imageblockStorageElements),
		};
		const uint32_t ids[] = { imageblock->widthSpecializationID, imageblock->heightSpecializationID, imageblock->wordCountSpecializationID };
		for (size_t i = 0; i < 3; ++i) {
			mapEntries.push_back({ ids[i], static_cast<uint32_t>(specializationData.size() * sizeof(uint32_t)), sizeof(uint32_t) });
			specializationData.push_back(values[i]);
		}
	} else if (threadgroupMemoryLength > _privateDevice->maxThreadgroupMemoryLength()) {
		throw std::invalid_argument("Threadgroup memory exceeds maxThreadgroupMemoryLength");
	}

	if (gridSize) {
		auto ids = func->functionInfo().gridSizeSpecializationIDs;
		if (!ids) {
			throw std::runtime_error("The function cannot skip the threads beyond a grid size");
		}
		const size_t dimensions[3] = { gridSize->width, gridSize->height, gridSize->depth };
		for (size_t i = 0; i < 3; ++i) {
			VkSpecializationMapEntry entry {};
			entry.constantID = (*ids)[i];
			entry.offset = specializationData.size() * sizeof(uint32_t);
			entry.size = sizeof(uint32_t);
			mapEntries.push_back(entry);
			// a dimension that does not fit in 32 bits cannot exclude any thread of a Vulkan dispatch
			specializationData.push_back(static_cast<uint32_t>(std::min<size_t>(dimensions[i], UINT32_MAX)));
		}
	}

	for (const auto& argument: func->functionInfo().threadgroupArguments) {
		auto length = threadgroupMemoryLengths.find(argument.index);
		size_t elements = length == threadgroupMemoryLengths.end() ? 0 : length->second / argument.elementSize;
		VkSpecializationMapEntry entry {};
		entry.constantID = argument.specializationID;
		entry.offset = specializationData.size() * sizeof(uint32_t);
		entry.size = sizeof(uint32_t);
		mapEntries.push_back(entry);
		// Vulkan cannot declare an array of zero elements
		specializationData.push_back(static_cast<uint32_t>(std::clamp<size_t>(elements, 1, UINT32_MAX)));
	}

	if (auto ids = func->functionInfo().stageInRegionSpecializationIDs) {
		const size_t values[6] = { stageInRegion.origin.x, stageInRegion.origin.y, stageInRegion.origin.z, stageInRegion.size.width, stageInRegion.size.height, stageInRegion.size.depth };
		for (size_t i = 0; i < 6; ++i) {
			VkSpecializationMapEntry entry {};
			entry.constantID = (*ids)[i];
			entry.offset = specializationData.size() * sizeof(uint32_t);
			entry.size = sizeof(uint32_t);
			mapEntries.push_back(entry);
			// the kernel reads 32-bit values
			specializationData.push_back(static_cast<uint32_t>(std::min<size_t>(values[i], UINT32_MAX)));
		}
	}

	if (auto functionSpecialization = func->specializationInfo()) {
		auto base = specializationData.size() * sizeof(uint32_t);
		auto entries = reinterpret_cast<const VkSpecializationMapEntry*>(functionSpecialization->pMapEntries);
		for (uint32_t i = 0; i < functionSpecialization->mapEntryCount; ++i) {
			auto entry = entries[i];
			entry.offset += base;
			mapEntries.push_back(entry);
		}
		auto words = static_cast<const uint32_t*>(functionSpecialization->pData);
		specializationData.insert(specializationData.end(), words, words + functionSpecialization->dataSize / sizeof(uint32_t));
	}

	// The constants are the only thing that differs between the pipelines of one pipeline state; whether there are grid
	// size constants changes their number, so it is part of the key too.
	auto key = specializationData;
	key.push_back(gridSize ? 1 : 0);
	std::unique_lock lock(_variantsMutex);
	if (auto found = _variantsByKey.find(key); found != _variantsByKey.end()) {
		_variants.splice(_variants.begin(), _variants, found->second);
		return found->second->second;
	}

	VkSpecializationInfo specInfo {};
	specInfo.mapEntryCount = mapEntries.size();
	specInfo.pMapEntries = mapEntries.data();
	specInfo.dataSize = specializationData.size() * sizeof(uint32_t);
	specInfo.pData = specializationData.data();

	VkComputePipelineCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = func->library()->entryPointModule(func->name());
	info.stage.pName = funcName.c_str();
	info.stage.pSpecializationInfo = &specInfo;
	info.layout = _layout;

	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo requiredSubgroupSize {};
	if (_requireSimdgroupWidth) {
		requiredSubgroupSize.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
		requiredSubgroupSize.requiredSubgroupSize = simdgroupWidth;
		info.stage.pNext = &requiredSubgroupSize;
		// Without the flag, a SPIR-V 1.5 module may get partial subgroups anywhere; Metal's SIMD-groups are full but
		// for a threadgroup's last. The flag needs the threadgroup's X size to be a multiple of the width.
		if (threadsPerThreadgroup.width % simdgroupWidth == 0) {
			info.stage.flags |= VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
		}
	}

	// Everything the Vulkan pipeline is made from. The set layouts and the push constants make up
	// its layout: pipelines of states whose layouts are defined identically can be used with either.
	Sha256 hash;
	const auto& code = func->library()->moduleDigest(funcName);
	hash.update(code.data(), code.size());
	const uint32_t sizes[] = { static_cast<uint32_t>(funcName.size()), static_cast<uint32_t>(mapEntries.size()),
		static_cast<uint32_t>(specializationData.size()), info.stage.flags, _requireSimdgroupWidth ? simdgroupWidth : 0,
		_usesResourceHeap ? 1u : 0u, _pushConstantRange.offset, _pushConstantRange.size,
		static_cast<uint32_t>(_descriptorSetLayouts.description.size()) };
	hash.update(sizes, sizeof(sizes));
	hash.update(funcName.data(), funcName.size());
	for (const auto& entry: mapEntries) {
		const uint32_t fields[] = { entry.constantID, entry.offset, static_cast<uint32_t>(entry.size) };
		hash.update(fields, sizeof(fields));
	}
	hash.update(specializationData.data(), specializationData.size() * sizeof(uint32_t));
	hash.update(_descriptorSetLayouts.description.data(), _descriptorSetLayouts.description.size() * sizeof(uint32_t));
	auto sharedKey = hash.finish();

	auto& shared = _privateDevice->sharedComputePipelines();
	auto variant = shared.find(sharedKey);
	if (!variant) {
		if (_privateDevice->createComputePipeline(info, &pipeline) != VK_SUCCESS) {
			throw std::runtime_error(formatPipelineCreationFailure(
				"compute pipeline \"" + funcName + "\"",
				func->library()->capabilities(funcName),
				_privateDevice->shaderCapabilityFeatures()));
		}
		variant = shared.insert(sharedKey, std::make_shared<ComputePipelineVariant>(_privateDevice, pipeline, sharedKey));
	}
	_variants.emplace_front(key, variant);
	_variantsByKey[std::move(key)] = _variants.begin();
	if (_variants.size() > maxKeptPipelines) {
		// an encoder that used it still holds it until its commands have run
		_variantsByKey.erase(_variants.back().first);
		_variants.pop_back();
	}
	return variant;
};

bool Indium::PrivateComputePipelineState::supportsPartialThreadgroups() const {
	return functionInfo().gridSizeSpecializationIDs.has_value();
};

std::string Indium::PrivateComputePipelineState::timingName() const {
	return "compute " + _descriptor.computeFunction->name();
};

const Indium::FunctionInfo& Indium::PrivateComputePipelineState::functionInfo() const {
	return std::dynamic_pointer_cast<PrivateFunction>(_descriptor.computeFunction)->functionInfo();
};

VkFormatFeatureFlags2 Indium::PrivateComputePipelineState::imageblockStorageFormatRequirements() const {
	if (!functionInfo().imageblock) return 0;
	auto function = std::dynamic_pointer_cast<PrivateFunction>(_descriptor.computeFunction);
	const auto& capabilities = function->library()->capabilities(function->name());
	VkFormatFeatureFlags2 required = 0;
	if (capabilities.count(SpirvCapability::StorageImageReadWithoutFormat)) {
		required |= VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT;
	}
	if (capabilities.count(SpirvCapability::StorageImageWriteWithoutFormat)) {
		required |= VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
	}
	return required;
}

std::shared_ptr<Indium::Device> Indium::PrivateComputePipelineState::device() {
	return _privateDevice;
};

size_t Indium::PrivateComputePipelineState::imageblockMemoryLength(Size dimensions) {
	auto imageblock = functionInfo().imageblock;
	if (!imageblock) return 0;
	if (!dimensions.width || !dimensions.height) return 0;
	if (dimensions.width > SIZE_MAX / dimensions.height || dimensions.width * dimensions.height > SIZE_MAX / imageblock->sampleLength) {
		throw std::overflow_error("Imageblock memory length overflows size_t");
	}
	return dimensions.width * dimensions.height * imageblock->sampleLength;
};

std::shared_ptr<Indium::FunctionHandle> Indium::PrivateComputePipelineState::functionHandle(std::shared_ptr<Function> function) {
	return linkedFunctionHandle(_privateDevice, _descriptor.linkedFunctions, function);
};

std::shared_ptr<Indium::ComputePipelineState> Indium::PrivateComputePipelineState::newComputePipelineState(const std::vector<std::shared_ptr<Function>>& functions) {
	throw std::runtime_error("TODO");
};

std::shared_ptr<Indium::VisibleFunctionTable> Indium::PrivateComputePipelineState::newVisibleFunctionTable(const VisibleFunctionTableDescriptor& descriptor) {
	return std::make_shared<PrivateVisibleFunctionTable>(_privateDevice, descriptor);
};

std::shared_ptr<Indium::IntersectionFunctionTable> Indium::PrivateComputePipelineState::newIntersectionFunctionTable(const IntersectionFunctionTableDescriptor& descriptor) {
	throw std::runtime_error("TODO");
};
