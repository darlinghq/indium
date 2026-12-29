#include <indium/render-pipeline.private.hpp>
#include <indium/device.private.hpp>
#include <indium/function-table.private.hpp>
#include <indium/library.private.hpp>
#include <indium/shader-capabilities.private.hpp>
#include <indium/types.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/vertex-plan.private.hpp>
#include <indium/tessellation.private.hpp>

#include <stdexcept>

namespace {
	void checkFragmentInterface(const Indium::PrivateDevice& device, const Indium::PrivateFunction& producer,
		const Indium::PrivateFunction& fragment, bool mesh, bool tessellated) {
		const auto& info = fragment.functionInfo();
		if (info.lodQuerySamplerUnavailable) {
			throw std::runtime_error("Shader function " + fragment.name() + " requires a directly bound scalar sampler for Metal texture LOD queries");
		}
		if (!info.lodQuerySamplerBindings.empty() && Indium::descriptorTotals(info).samplers > device.maxPerStageDescriptorSamplers()) {
			throw std::runtime_error("Metal texture LOD query samplers exceed maxPerStageDescriptorSamplers in " + fragment.name());
		}
		if (!info.usesExplicitInterpolation) return;
		std::vector<uint32_t> fragmentWords;
		const bool rewritePull = device.pullInterpolationUsesCenterW();
		auto module = fragment.library()->fragmentModuleLinkedTo(fragment.name(), producer.functionInfo().stageInterface, {}, false,
			mesh ? 2 : 1, mesh ? 3 : Iridium::resourceHeapSet, rewritePull ? &fragmentWords : nullptr);
		if (!module) throw std::runtime_error("The fragment interpolant interface could not be linked for " + fragment.name());
		if (rewritePull) {
			std::vector<uint32_t> producerWords;
			if (!mesh && !tessellated) producerWords = producer.library()->words(producer.name());
			const auto& limits = device.properties().limits;
			const auto locations = std::min(limits.maxVertexOutputComponents, limits.maxFragmentInputComponents) / 4;
			Indium::rewritePerspectivePullInterpolation(producerWords, producer.name(), fragmentWords, fragment.name(), locations);
		}
	}

void checkStageIO(const std::shared_ptr<Indium::PrivateFunction>& function, const Indium::PrivateDevice& device) {
	using Indium::StageIOFeature;
	if (!function) return;
	if (function->functionInfo().writesStencilUnsupported) {
		throw std::runtime_error("The fragment function writes the stencil reference, which this device cannot do (it has no VK_EXT_shader_stencil_export)");
	}
	auto missing = function->functionInfo().unsupportedStageIOFeatures;
	auto needs = [&](StageIOFeature feature) { return (missing & stageIOFeatureBit(feature)) != 0; };
	if (needs(StageIOFeature::Layer)) {
		throw std::runtime_error("The function " + function->name() + " uses layered output, which this device cannot do (shaderOutputLayer is not supported)");
	}
	if (needs(StageIOFeature::ViewportIndex)) {
		if (!device.shaderOutputViewportIndexEnabled()) {
			throw std::runtime_error("The function " + function->name() + " selects a viewport, which this device cannot do (shaderOutputViewportIndex is not supported)");
		}
		throw std::runtime_error("The function " + function->name() + " selects a viewport, which this device cannot do (multiViewport is not supported)");
	}
	if (needs(StageIOFeature::ClipDistance)) {
		throw std::runtime_error("The function " + function->name() + " writes clip distances, which this device cannot do (shaderClipDistance is not supported)");
	}
	if (needs(StageIOFeature::SampleRateShading)) {
		throw std::runtime_error("The function " + function->name() + " needs per-sample shading, which this device cannot do (sampleRateShading is not supported)");
	}
	if (needs(StageIOFeature::PrimitiveId)) {
		throw std::runtime_error("The function " + function->name() + " reads the primitive id, which this device cannot do (geometryShader is not supported)");
	}
	if (needs(StageIOFeature::DrawParameters)) {
		throw std::runtime_error("The function " + function->name() + " reads base vertex or base instance, which this device cannot do (shaderDrawParameters is not supported)");
	}
	if (needs(StageIOFeature::PostDepthCoverage)) {
		throw std::runtime_error("The function " + function->name() + " reads post-depth coverage, which this device cannot do (it has no VK_EXT_post_depth_coverage)");
	}
	if (needs(StageIOFeature::Barycentric)) {
		throw std::runtime_error("The function " + function->name() + " needs fragmentShaderBarycentric (VK_KHR_fragment_shader_barycentric), which is not supported");
	}
	if (needs(StageIOFeature::PixelInterlock)) {
		throw std::runtime_error("The function " + function->name() + " needs fragmentShaderPixelInterlock (VK_EXT_fragment_shader_interlock), which is not supported");
	}
	if (needs(StageIOFeature::SampleInterlock)) {
		throw std::runtime_error("The function " + function->name() + " needs fragmentShaderSampleInterlock (VK_EXT_fragment_shader_interlock), which is not supported");
	}
}

}

Indium::RenderPipelineState::~RenderPipelineState() {};

std::shared_ptr<Indium::Device> Indium::PrivateRenderPipelineState::device() {
	return _privateDevice;
};

std::shared_ptr<Indium::FunctionHandle> Indium::PrivateRenderPipelineState::functionHandle(std::shared_ptr<Function> function, RenderStages stage) {
	if (stage == RenderStages::Vertex) {
		return linkedFunctionHandle(_privateDevice, _vertexLinkedFunctions, function);
	}
	if (stage == RenderStages::Fragment) {
		return linkedFunctionHandle(_privateDevice, _fragmentLinkedFunctions, function);
	}
	return nullptr;
};

std::shared_ptr<Indium::VisibleFunctionTable> Indium::PrivateRenderPipelineState::newVisibleFunctionTable(const VisibleFunctionTableDescriptor& descriptor, RenderStages stage) {
	if (stage != RenderStages::Vertex && stage != RenderStages::Fragment) {
		return nullptr;
	}
	return std::make_shared<PrivateVisibleFunctionTable>(_privateDevice, descriptor);
};

Indium::PrivateRenderPipelineState::PrivateRenderPipelineState(std::shared_ptr<PrivateDevice> device, const RenderPipelineDescriptor& descriptor):
	_privateDevice(device),
	_descriptorSetLayouts(_privateDevice)
{
	_colorAttachments = descriptor.colorAttachments;
	_vertexDescriptor = descriptor.vertexDescriptor;
	_primitiveTopology = descriptor.inputPrimitiveTopology;
	_rasterSampleCount = sampleCountToVk(descriptor.rasterSampleCount);
	_tessellationPartitionMode = descriptor.tessellationPartitionMode;
	_tessellationOutputWindingOrder = descriptor.tessellationOutputWindingOrder;
	_supportIndirectCommandBuffers = descriptor.supportIndirectCommandBuffers;

	_vertexFunction = std::dynamic_pointer_cast<PrivateFunction>(descriptor.vertexFunction);
	_fragmentFunction = std::dynamic_pointer_cast<PrivateFunction>(descriptor.fragmentFunction);

	if (!_vertexFunction) {
		throw std::runtime_error("Vertex function cannot be null in render pipeline");
	}
	if (_vertexFunction->functionType() == FunctionType::PostTessellationVertex) {
		if (!_privateDevice->tessellationShaderEnabled()) {
			throw std::runtime_error("The post-tessellation vertex function needs the Vulkan tessellationShader feature, which this device does not support");
		}
		if (descriptor.tessellationFactorFormat != TessellationFactorFormat::Half) {
			throw std::runtime_error("A tessellation pipeline supports only half-precision tessellation factors");
		}
		if (descriptor.tessellationControlPointIndexType != TessellationControlPointIndexType::None
			&& descriptor.tessellationControlPointIndexType != TessellationControlPointIndexType::UInt16
			&& descriptor.tessellationControlPointIndexType != TessellationControlPointIndexType::UInt32) {
			throw std::runtime_error("tessellationControlPointIndexType is invalid");
		}
		if (descriptor.tessellationFactorStepFunction != TessellationFactorStepFunction::Constant
			&& descriptor.tessellationFactorStepFunction != TessellationFactorStepFunction::PerPatch
			&& descriptor.tessellationFactorStepFunction != TessellationFactorStepFunction::PerInstance
			&& descriptor.tessellationFactorStepFunction != TessellationFactorStepFunction::PerPatchAndPerInstance) {
			throw std::runtime_error("tessellationFactorStepFunction is invalid");
		}
		if (descriptor.tessellationPartitionMode != TessellationPartitionMode::Pow2
			&& descriptor.tessellationPartitionMode != TessellationPartitionMode::Integer
			&& descriptor.tessellationPartitionMode != TessellationPartitionMode::FractionalOdd
			&& descriptor.tessellationPartitionMode != TessellationPartitionMode::FractionalEven) {
			throw std::runtime_error("tessellationPartitionMode is invalid");
		}
		if (descriptor.tessellationOutputWindingOrder != Winding::Clockwise
			&& descriptor.tessellationOutputWindingOrder != Winding::CounterClockwise) {
			throw std::runtime_error("tessellationOutputWindingOrder is invalid");
		}
		if (descriptor.maxTessellationFactor < 1
			|| descriptor.maxTessellationFactor > _privateDevice->properties().limits.maxTessellationGenerationLevel) {
			throw std::runtime_error("maxTessellationFactor is outside the device's tessellation limit");
		}
		_tessellationStages = std::make_unique<TessellationStages>(_privateDevice, *_vertexFunction, descriptor);
	}
	checkRenderLinkedFunctions(descriptor.vertexFunction, descriptor.vertexLinkedFunctions);
	checkRenderLinkedFunctions(descriptor.fragmentFunction, descriptor.fragmentLinkedFunctions);
	_vertexFunction = std::dynamic_pointer_cast<PrivateFunction>(linkPipelineFunction(_privateDevice,
		descriptor.vertexFunction, descriptor.vertexLinkedFunctions, descriptor.vertexPreloadedLibraries));
	if (descriptor.fragmentFunction) {
		_fragmentFunction = std::dynamic_pointer_cast<PrivateFunction>(linkPipelineFunction(_privateDevice,
			descriptor.fragmentFunction, descriptor.fragmentLinkedFunctions, descriptor.fragmentPreloadedLibraries));
	}
	if (_fragmentFunction && _fragmentFunction->functionInfo().fragmentImageblock) {
		throw std::invalid_argument("Fragment functions with imageblock_data require ordered fragment imageblock access, which is not supported");
	}
	_vertexLinkedFunctions = descriptor.vertexLinkedFunctions;
	_fragmentLinkedFunctions = descriptor.fragmentLinkedFunctions;
	for (const auto& function: { _vertexFunction, _fragmentFunction }) {
		if (function && !function->functionInfo().resourceArrayUnavailableReason.empty()) {
			throw std::invalid_argument(function->functionInfo().resourceArrayUnavailableReason);
		}
	}
	checkStageIO(_vertexFunction, *_privateDevice);
	checkStageIO(_fragmentFunction, *_privateDevice);
	_vertexFunction->library()->requireShaderFeatures(_vertexFunction->name(), _tessellationStages
		? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : VK_SHADER_STAGE_VERTEX_BIT);
	if (_fragmentFunction) {
		_fragmentFunction->library()->requireShaderFeatures(_fragmentFunction->name(), VK_SHADER_STAGE_FRAGMENT_BIT);
		checkFragmentInterface(*_privateDevice, *_vertexFunction, *_fragmentFunction, false, bool(_tessellationStages));
	}

	// the descriptor set limits apply to the sets of both stages together
	if (hasResourceArrays(_vertexFunction->functionInfo()) || (_fragmentFunction
		&& (hasResourceArrays(_fragmentFunction->functionInfo()) || !_fragmentFunction->functionInfo().lodQuerySamplerBindings.empty()))) {
		auto totals = descriptorTotals(_vertexFunction->functionInfo());
		if (_fragmentFunction) {
			totals += descriptorTotals(_fragmentFunction->functionInfo());
		}
		auto reason = exceedsDescriptorSetLimits(_privateDevice->properties().limits, totals, "The render pipeline");
		if (!reason.empty()) {
			throw std::runtime_error(reason);
		}
	}

	_descriptorSetLayouts.processFunction(_vertexFunction, 0);
	_descriptorSetLayouts.processFunction(_fragmentFunction, 1);

	if (_vertexDescriptor && !_tessellationStages) {
		// the locations the vertex function reads; a function that lists none (reflection from a
		// producer that does not report inputs) keeps every described attribute
		std::optional<std::unordered_set<size_t>> consumedLocations;
		for (const auto& binding: _vertexFunction->functionInfo().bindings) {
			if (binding.type == BindingType::VertexInput) {
				if (!consumedLocations) {
					consumedLocations.emplace();
				}
				consumedLocations->insert(binding.index);
			}
		}

		auto plan = planVertexInput(*_vertexDescriptor, consumedLocations, PrivateDevice::fallbackBufferSize);

		for (size_t vulkanIndex = 0; vulkanIndex < plan.bindings.size(); ++vulkanIndex) {
			const auto& binding = plan.bindings[vulkanIndex];

			VkVertexInputBindingDescription bindingDesc {};
			bindingDesc.binding = vulkanIndex;
			bindingDesc.stride = binding.stride;
			bindingDesc.inputRate = binding.perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
			_vertexBindingDescs.push_back(bindingDesc);

			_vertexInputBindings.push_back(binding.metalIndex);
			_vertexInputFallbackSafe.push_back(binding.fallbackSafe);
			_vertexInputStrides.push_back(binding.dynamicStride ? vertexStrideDynamic : binding.stride);
			_vertexInputExtents.push_back(0);
			_usesDynamicVertexStride |= binding.dynamicStride;
		}

		for (const auto& attribute: plan.attributes) {
			VkVertexInputAttributeDescription attrDesc {};
			attrDesc.location = attribute.location;
			attrDesc.binding = attribute.binding;
			attrDesc.format = vertexFormatToVkFormat(attribute.format);
			attrDesc.offset = attribute.offset;
			_vertexAttrDescs.push_back(attrDesc);
			_vertexInputExtents[attribute.binding] = std::max(_vertexInputExtents[attribute.binding], attribute.offset + vertexFormatSize(attribute.format));
		}
	}

	for (const auto& function: { _vertexFunction, _fragmentFunction }) {
		_usesResourceHeap = _usesResourceHeap || (function && function->functionInfo().usesResourceHeap);
	}
	auto setLayouts = pipelineSetLayouts(*_privateDevice, _descriptorSetLayouts.layouts.data(), 2, _usesResourceHeap);

	VkPipelineLayoutCreateInfo layoutCreateInfo {};
	layoutCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layoutCreateInfo.setLayoutCount = setLayouts.size();
	layoutCreateInfo.pSetLayouts = setLayouts.data();

	// the per-draw texture flags of the functions that read them (see FunctionReflection::textureFlags)
	std::vector<VkPushConstantRange> pushRanges;
	for (const auto& [function, stage]: { std::pair { _vertexFunction, _tessellationStages
		? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : VK_SHADER_STAGE_VERTEX_BIT },
		std::pair { _fragmentFunction, VK_SHADER_STAGE_FRAGMENT_BIT } }) {
		if (function) {
			if (auto flags = function->functionInfo().textureFlags) {
				pushRanges.push_back({ static_cast<VkShaderStageFlags>(stage), flags->pushConstantOffset, flags->pushConstantSize });
			}
		}
	}
	if (_tessellationStages) {
		pushRanges.push_back({ VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
			tessellationDrawAddressOffset, sizeof(uint64_t) });
	}
	layoutCreateInfo.pushConstantRangeCount = pushRanges.size();
	layoutCreateInfo.pPushConstantRanges = pushRanges.data();

	if (DynamicVK::vkCreatePipelineLayout(_privateDevice->device(), &layoutCreateInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
		abort();
	}
};

Indium::PrivateRenderPipelineState::PrivateRenderPipelineState(std::shared_ptr<PrivateDevice> device, const MeshRenderPipelineDescriptor& descriptor):
	_privateDevice(device),
	_descriptorSetLayouts(_privateDevice)
{
	_meshPipeline = true;
	_colorAttachments = descriptor.colorAttachments;
	_rasterSampleCount = sampleCountToVk(descriptor.rasterSampleCount);
	_objectFunction = std::dynamic_pointer_cast<PrivateFunction>(descriptor.objectFunction);
	_meshFunction = std::dynamic_pointer_cast<PrivateFunction>(descriptor.meshFunction);
	_fragmentFunction = std::dynamic_pointer_cast<PrivateFunction>(descriptor.fragmentFunction);
	_supportIndirectCommandBuffers = descriptor.supportIndirectCommandBuffers;
	_requiredThreadsPerObjectThreadgroup = {};
	_requiredThreadsPerMeshThreadgroup = {};
	_maxTotalThreadsPerThreadgroup = 0;

	if (!_privateDevice->meshShaderEnabled()) {
		throw std::runtime_error("Mesh render pipelines need VK_EXT_mesh_shader with taskShader and meshShader");
	}
	if (!_meshFunction || _meshFunction->functionInfo().functionType != FunctionType::Mesh) {
		throw std::invalid_argument("The mesh function of a mesh render pipeline is not a mesh function");
	}
	if (_objectFunction && _objectFunction->functionInfo().functionType != FunctionType::Object) {
		throw std::invalid_argument("The object function of a mesh render pipeline is not an object function");
	}
	if (_fragmentFunction && _fragmentFunction->functionInfo().functionType != FunctionType::Fragment) {
		throw std::invalid_argument("The fragment function of a mesh render pipeline is not a fragment function");
	}
	if (_fragmentFunction && _fragmentFunction->functionInfo().fragmentImageblock) {
		throw std::invalid_argument("Fragment functions with imageblock_data require ordered fragment imageblock access, which is not supported");
	}
	DescriptorTotals totals;
	bool checkDescriptorLimits = false;
	for (const auto& function: { _objectFunction, _meshFunction, _fragmentFunction }) {
		if (!function) continue;
		const auto& info = function->functionInfo();
		if (!info.externalFunctions.empty()) {
			throw std::invalid_argument("The mesh pipeline function " + function->name()
				+ " requires the external symbol " + info.externalFunctions.front());
		}
		if (!info.resourceArrayUnavailableReason.empty()) {
			throw std::invalid_argument(info.resourceArrayUnavailableReason);
		}
		checkStageIO(function, *_privateDevice);
		auto stage = info.functionType == FunctionType::Object ? VK_SHADER_STAGE_TASK_BIT_EXT
			: info.functionType == FunctionType::Mesh ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_FRAGMENT_BIT;
		function->library()->requireShaderFeatures(function->name(), stage);
		const auto& capabilities = function->library()->capabilities(function->name());
		const auto& features = _privateDevice->shaderCapabilityFeatures();
		if (!missingShaderCapabilities(capabilities, features).empty()) {
			throw std::invalid_argument(formatPipelineCreationFailure("mesh render pipeline", capabilities, features));
		}
		checkDescriptorLimits = checkDescriptorLimits || hasResourceArrays(info) || !info.lodQuerySamplerBindings.empty();
		totals += descriptorTotals(info);
	}
	if (_fragmentFunction) checkFragmentInterface(*_privateDevice, *_meshFunction, *_fragmentFunction, true, false);
	if (checkDescriptorLimits) {
		auto reason = exceedsDescriptorSetLimits(_privateDevice->properties().limits, totals, "The mesh render pipeline");
		if (!reason.empty()) throw std::invalid_argument(reason);
	}

	const auto& properties = _privateDevice->meshShaderProperties();
	const auto& meshInfo = _meshFunction->functionInfo();
	if (meshInfo.meshSharedMemoryLength > properties.maxMeshSharedMemorySize ||
		meshInfo.staticThreadgroupMemoryLength > properties.maxMeshSharedMemorySize - meshInfo.meshSharedMemoryLength) {
		throw std::invalid_argument("The mesh function exceeds maxMeshSharedMemorySize");
	}
	if (_objectFunction && _objectFunction->functionInfo().staticThreadgroupMemoryLength > properties.maxTaskSharedMemorySize) {
		throw std::invalid_argument("The object function exceeds maxTaskSharedMemorySize");
	}
	auto configureStage = [](const char* stage, const std::shared_ptr<PrivateFunction>& function,
		size_t descriptorLimit, const Size& required, uint32_t deviceInvocations, const uint32_t deviceSize[3],
		const char* invocationLimit, const char* sizeLimit, size_t& maximum, Size& requiredResult) {
		maximum = deviceInvocations;
		if (descriptorLimit) maximum = std::min(maximum, descriptorLimit);
		if (function && function->functionInfo().maxTotalThreadsPerThreadgroup) {
			auto functionLimit = function->functionInfo().maxTotalThreadsPerThreadgroup;
			if (functionLimit > deviceInvocations) {
				throw std::invalid_argument(std::string("The ") + stage + " function allows " + std::to_string(functionLimit) +
					" threads per threadgroup, more than " + invocationLimit + " (" + std::to_string(deviceInvocations) + ")");
			}
			maximum = std::min(maximum, functionLimit);
		}
		if (required.width || required.height || required.depth) {
			if (!required.width || !required.height || !required.depth || required.width > deviceSize[0] ||
				required.height > deviceSize[1] || required.depth > deviceSize[2] ||
				required.width * required.height * required.depth > maximum) {
				throw std::invalid_argument(std::string("The required ") + stage + " threadgroup size exceeds " +
					sizeLimit + " or " + invocationLimit);
			}
			requiredResult = required;
			maximum = required.width * required.height * required.depth;
		}
	};
	configureStage("object", _objectFunction, descriptor.maxTotalThreadsPerObjectThreadgroup,
		descriptor.requiredThreadsPerObjectThreadgroup, properties.maxTaskWorkGroupInvocations,
		properties.maxTaskWorkGroupSize, "maxTaskWorkGroupInvocations", "maxTaskWorkGroupSize",
		_maxTotalThreadsPerObjectThreadgroup, _requiredThreadsPerObjectThreadgroup);
	configureStage("mesh", _meshFunction, descriptor.maxTotalThreadsPerMeshThreadgroup,
		descriptor.requiredThreadsPerMeshThreadgroup, properties.maxMeshWorkGroupInvocations,
		properties.maxMeshWorkGroupSize, "maxMeshWorkGroupInvocations", "maxMeshWorkGroupSize",
		_maxTotalThreadsPerMeshThreadgroup, _requiredThreadsPerMeshThreadgroup);

	if (_objectFunction) {
		auto payload = std::max(descriptor.payloadMemoryLength, _objectFunction->functionInfo().payloadMemoryLength);
		payload = std::max(payload, _meshFunction->functionInfo().payloadMemoryLength);
		if (payload > properties.maxTaskPayloadSize) {
			throw std::invalid_argument("The object payload exceeds maxTaskPayloadSize");
		}
	}
	_maxTotalThreadgroupsPerMeshGrid = descriptor.maxTotalThreadgroupsPerMeshGrid;
	if (_objectFunction && _objectFunction->functionInfo().maxTotalThreadgroupsPerMeshGrid) {
		auto functionLimit = _objectFunction->functionInfo().maxTotalThreadgroupsPerMeshGrid;
		if (functionLimit > properties.maxMeshWorkGroupTotalCount) {
			throw std::invalid_argument("The object function's mesh grid exceeds maxMeshWorkGroupTotalCount");
		}
		_maxTotalThreadgroupsPerMeshGrid = _maxTotalThreadgroupsPerMeshGrid
			? std::min(_maxTotalThreadgroupsPerMeshGrid, functionLimit) : functionLimit;
	}
	if (!_maxTotalThreadgroupsPerMeshGrid) {
		_maxTotalThreadgroupsPerMeshGrid = properties.maxMeshWorkGroupTotalCount;
	}
	_objectThreadExecutionWidth = properties.maxPreferredTaskWorkGroupInvocations;
	_meshThreadExecutionWidth = properties.maxPreferredMeshWorkGroupInvocations;

	_descriptorSetLayouts.processFunction(_objectFunction, 0);
	_descriptorSetLayouts.processFunction(_meshFunction, 1);
	_descriptorSetLayouts.processFunction(_fragmentFunction, 2);
	for (const auto& function: { _objectFunction, _meshFunction, _fragmentFunction }) {
		_usesResourceHeap = _usesResourceHeap || (function && function->functionInfo().usesResourceHeap);
	}
	constexpr uint32_t meshResourceHeapSet = 3;
	auto setLayouts = pipelineSetLayouts(*_privateDevice, _descriptorSetLayouts.layouts.data(), 3,
		_usesResourceHeap, meshResourceHeapSet);

	VkPipelineLayoutCreateInfo layoutCreateInfo {};
	layoutCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layoutCreateInfo.setLayoutCount = setLayouts.size();
	layoutCreateInfo.pSetLayouts = setLayouts.data();
	std::vector<VkPushConstantRange> pushRanges;
	for (const auto& [function, stage]: {
		std::pair { _objectFunction, VK_SHADER_STAGE_TASK_BIT_EXT },
		std::pair { _meshFunction, VK_SHADER_STAGE_MESH_BIT_EXT },
		std::pair { _fragmentFunction, VK_SHADER_STAGE_FRAGMENT_BIT },
	}) {
		if (function && function->functionInfo().textureFlags) {
			auto flags = *function->functionInfo().textureFlags;
			for (const auto& range: pushRanges) {
				if (uint64_t { flags.pushConstantOffset } < uint64_t { range.offset } + range.size &&
					uint64_t { range.offset } < uint64_t { flags.pushConstantOffset } + flags.pushConstantSize) {
					throw std::invalid_argument("Mesh pipeline texture flags use overlapping push constant ranges");
				}
			}
			pushRanges.push_back({ static_cast<VkShaderStageFlags>(stage), flags.pushConstantOffset, flags.pushConstantSize });
		}
	}
	layoutCreateInfo.pushConstantRangeCount = pushRanges.size();
	layoutCreateInfo.pPushConstantRanges = pushRanges.data();
	if (DynamicVK::vkCreatePipelineLayout(_privateDevice->device(), &layoutCreateInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
		throw std::runtime_error("Vulkan could not create the mesh pipeline layout");
	}
}

// Everything vkCreateGraphicsPipelines takes by pointer lives here, so that it outlives recreatePipeline() and a
// variant can be created from it later. The members are only ever assigned to after construction, never moved.
struct Indium::PrivateRenderPipelineState::PipelineRecipe {
	std::string vertexFunctionName;
	std::string objectFunctionName;
	std::string meshFunctionName;
	std::string fragmentFunctionName;
	std::vector<VkPipelineShaderStageCreateInfo> stages;
	VkDevice ownedModuleDevice = VK_NULL_HANDLE;
	std::array<VkShaderModule, 2> ownedModules {};

	~PipelineRecipe() {
		for (auto module: ownedModules) {
			if (module) DynamicVK::vkDestroyShaderModule(ownedModuleDevice, module, nullptr);
		}
	}
	// the fragment function's specialization with its sample count added, when it reads one
	std::vector<VkSpecializationMapEntry> fragmentSpecializationEntries;
	std::vector<uint32_t> fragmentSpecializationData;
	VkSpecializationInfo fragmentSpecialization {};
	VkPipelineVertexInputStateCreateInfo vertexInputState {};
	VkPipelineInputAssemblyStateCreateInfo inputAssemblyState {};
	VkPipelineTessellationStateCreateInfo tesselationState {};
	bool tessellation = false;
	VkPipelineViewportStateCreateInfo viewportState {};
	VkPipelineRasterizationStateCreateInfo rasterizationState {};
	VkPipelineMultisampleStateCreateInfo multisampleState {};
	VkPipelineDepthStencilStateCreateInfo depthStencilState {};
	std::vector<VkPipelineColorBlendAttachmentState> colorBlendStates;
	VkPipelineColorBlendStateCreateInfo colorBlendState {};
	std::vector<VkDynamicState> dynamicStates;
	VkPipelineDynamicStateCreateInfo dynamicState {};
	VkGraphicsPipelineCreateInfo pipelineCreateInfo {};

	// a topology class is 0 for points, 1 for lines and 2 for triangles
	// `renderPass` is the one the draw that asks for the pipeline is made in: any pass compatible with the one the
	// recipe was first made for does, and unlike that one it is known to be alive
	VkPipeline create(Indium::PrivateDevice& device, size_t topologyClass, bool lines, bool clamp, VkRenderPass renderPass) {
		static constexpr VkPrimitiveTopology topologies[3] = {
			VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
		};
		inputAssemblyState.topology = tessellation ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : topologies[topologyClass];
		rasterizationState.polygonMode = lines ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
		rasterizationState.depthClampEnable = clamp ? VK_TRUE : VK_FALSE;
		pipelineCreateInfo.renderPass = renderPass;

		VkPipeline pipeline = VK_NULL_HANDLE;
		if (device.createGraphicsPipeline(pipelineCreateInfo, &pipeline) != VK_SUCCESS) {
			return VK_NULL_HANDLE;
		}
		return pipeline;
	}

	VkPipeline createMesh(Indium::PrivateDevice& device, const std::shared_ptr<PrivateFunction>& objectFunction,
		const std::shared_ptr<PrivateFunction>& meshFunction, Size objectThreads, Size meshThreads,
		const std::unordered_map<size_t, size_t>& objectThreadgroupMemoryLengths,
		bool lines, bool clamp, VkRenderPass renderPass) {
		auto meshStages = stages;
		std::array<std::vector<VkSpecializationMapEntry>, 2> entries;
		std::array<std::vector<uint32_t>, 2> data;
		std::array<VkSpecializationInfo, 2> infos {};
		auto specialize = [&](size_t stageIndex, const std::shared_ptr<PrivateFunction>& function, Size size,
			const std::unordered_map<size_t, size_t>* memoryLengths) {
			if (!function) return;
			auto& stageEntries = entries[stageIndex];
			auto& stageData = data[stageIndex];
			stageData = { static_cast<uint32_t>(size.width), static_cast<uint32_t>(size.height), static_cast<uint32_t>(size.depth) };
			for (uint32_t i = 0; i < 3; ++i) {
				stageEntries.push_back({ i, static_cast<uint32_t>(i * sizeof(uint32_t)), sizeof(uint32_t) });
			}
			for (const auto& argument: function->functionInfo().threadgroupArguments) {
				size_t bytes = 0;
				if (memoryLengths) {
					if (auto found = memoryLengths->find(argument.index); found != memoryLengths->end()) bytes = found->second;
				}
				VkSpecializationMapEntry entry {};
				entry.constantID = argument.specializationID;
				entry.offset = stageData.size() * sizeof(uint32_t);
				entry.size = sizeof(uint32_t);
				stageEntries.push_back(entry);
				stageData.push_back(static_cast<uint32_t>(std::clamp<size_t>(bytes / argument.elementSize, 1, UINT32_MAX)));
			}
			if (auto functionSpecialization = function->specializationInfo()) {
				auto base = stageData.size() * sizeof(uint32_t);
				for (uint32_t i = 0; i < functionSpecialization->mapEntryCount; ++i) {
					auto entry = functionSpecialization->pMapEntries[i];
					entry.offset += base;
					stageEntries.push_back(entry);
				}
				auto words = static_cast<const uint32_t*>(functionSpecialization->pData);
				stageData.insert(stageData.end(), words, words + functionSpecialization->dataSize / sizeof(uint32_t));
			}
			auto& info = infos[stageIndex];
			info.mapEntryCount = stageEntries.size();
			info.pMapEntries = stageEntries.data();
			info.dataSize = stageData.size() * sizeof(uint32_t);
			info.pData = stageData.data();
			meshStages[stageIndex].pSpecializationInfo = &info;
		};
		size_t meshStageIndex = objectFunction ? 1 : 0;
		if (objectFunction) specialize(0, objectFunction, objectThreads, &objectThreadgroupMemoryLengths);
		specialize(meshStageIndex, meshFunction, meshThreads, nullptr);

		auto info = pipelineCreateInfo;
		info.stageCount = meshStages.size();
		info.pStages = meshStages.data();
		rasterizationState.polygonMode = lines ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
		rasterizationState.depthClampEnable = clamp ? VK_TRUE : VK_FALSE;
		info.renderPass = renderPass;
		VkPipeline pipeline = VK_NULL_HANDLE;
		if (device.createGraphicsPipeline(info, &pipeline) != VK_SUCCESS) return VK_NULL_HANDLE;
		return pipeline;
	}
};

Indium::PrivateRenderPipelineState::~PrivateRenderPipelineState() {
	std::unique_lock lock(_mutex);
	for (auto& passClass: _passClasses) {
		destroyVariantsLocked(passClass);
		destroyPipelinesLocked(passClass);
	}

	if (_pipelineLayout) {
		DynamicVK::vkDestroyPipelineLayout(_privateDevice->device(), _pipelineLayout, nullptr);
		_pipelineLayout = VK_NULL_HANDLE;
	}
};

void Indium::PrivateRenderPipelineState::recreatePipeline(VkRenderPass compatibleRenderPass, bool force, bool inputAttachments) {
	// without VK_FORMAT_A8_UNORM_KHR an A8Unorm attachment is the red channel of an R8 image (see PrivateDevice::textureVkFormat)
	auto a8UnormIsStoredAsR8 = [this](PixelFormat format) {
		return format == PixelFormat::A8Unorm && !_privateDevice->nativeA8UnormEnabled();
	};
	std::unique_lock lock(_mutex);
	auto& passClass = _passClasses[inputAttachments ? 1 : 0];

	if (!force && passClass.recipe) {
		// assumes that the current pipeline is compatible with the given render pass
		return;
	}

	destroyVariantsLocked(passClass);
	destroyPipelinesLocked(passClass);

	auto recipe = std::make_shared<PipelineRecipe>();

	auto& vertexFunctionName = recipe->vertexFunctionName;
	auto& fragmentFunctionName = recipe->fragmentFunctionName;
	if (!_meshPipeline) vertexFunctionName = _vertexFunction->name();
	if (_fragmentFunction) {
		fragmentFunctionName = _fragmentFunction->name();
	}
	auto& stages = recipe->stages;

	VkPipelineShaderStageCreateInfo shaderStage {};
	shaderStage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;

	if (_meshPipeline) {
		constexpr uint32_t meshResourceHeapSet = 3;
		if (_objectFunction) {
			recipe->objectFunctionName = _objectFunction->name();
			shaderStage.stage = VK_SHADER_STAGE_TASK_BIT_EXT;
			shaderStage.module = _objectFunction->library()->meshPipelineEntryModule(recipe->objectFunctionName, 0, meshResourceHeapSet);
			shaderStage.pName = recipe->objectFunctionName.c_str();
			shaderStage.pSpecializationInfo = nullptr;
			if (shaderStage.module == VK_NULL_HANDLE) throw std::runtime_error("The object entry point could not be made into a Vulkan shader module");
			stages.push_back(shaderStage);
		}
		recipe->meshFunctionName = _meshFunction->name();
		shaderStage.stage = VK_SHADER_STAGE_MESH_BIT_EXT;
		shaderStage.module = _meshFunction->library()->meshPipelineEntryModule(recipe->meshFunctionName, 1, meshResourceHeapSet);
		shaderStage.pName = recipe->meshFunctionName.c_str();
		shaderStage.pSpecializationInfo = nullptr;
		if (shaderStage.module == VK_NULL_HANDLE) throw std::runtime_error("The mesh entry point could not be made into a Vulkan shader module");
		stages.push_back(shaderStage);
	} else if (_tessellationStages) {
		shaderStage.stage = VK_SHADER_STAGE_VERTEX_BIT;
		shaderStage.module = _tessellationStages->vertexModule();
		shaderStage.pName = "main";
		shaderStage.pSpecializationInfo = nullptr;
		stages.push_back(shaderStage);
		shaderStage.stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
		shaderStage.module = _tessellationStages->controlModule();
		stages.push_back(shaderStage);
		shaderStage.stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
		shaderStage.module = _vertexFunction->library()->tessellationEvaluationModule(vertexFunctionName,
			_tessellationPartitionMode, _tessellationOutputWindingOrder);
		if (shaderStage.module == VK_NULL_HANDLE) {
			throw std::runtime_error("Cannot create the pipeline-specific tessellation evaluation module");
		}
		shaderStage.pName = vertexFunctionName.c_str();
		shaderStage.pSpecializationInfo = _vertexFunction->specializationInfo();
		stages.push_back(shaderStage);
	} else {
		shaderStage.stage = VK_SHADER_STAGE_VERTEX_BIT;
		shaderStage.module = _vertexFunction->library()->entryPointModule(vertexFunctionName);
		shaderStage.pName = vertexFunctionName.c_str();
		shaderStage.pSpecializationInfo = _vertexFunction->specializationInfo();
		stages.push_back(shaderStage);
	}

	if (_fragmentFunction) {
		shaderStage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		// QUIRK: the source color of a blend into an extended-range attachment is clamped to the range of the format (codes 0 to
		// 1023, alpha 0 to 1) before it is blended, so the fragment function clamps its outputs for those attachments. Other
		// formats are not clamped. Not documented. Evidence: black-box observation on macOS 27.0.1 arm64 (tier 2).
		// Test: the blend check of test/extended-range-formats.
		std::vector<OutputClamp> clamps;
		for (size_t i = 0; i < _colorAttachments.size(); ++i) {
			const auto& attachment = _colorAttachments[i];
			if (a8UnormIsStoredAsR8(attachment.pixelFormat)) {
				clamps.push_back({ static_cast<uint32_t>(i), {}, {}, true });
				continue;
			}
			if (attachment.blendingEnabled && pixelFormatIsExtendedRange(attachment.pixelFormat)) {
				bool srgb = ExtendedRange::isSRGB(attachment.pixelFormat);
				float low = ExtendedRange::decodeColor(0, srgb), high = ExtendedRange::decodeColor(ExtendedRange::maxRenderedCode, srgb);
				clamps.push_back({ static_cast<uint32_t>(i), { low, low, low, 0.0f }, { high, high, high, 1.0f } });
			}
		}
		// A function that reads the color attachments of a multisampled pass runs for each sample and reads that sample, as
		// observed on macOS 27.3 arm64 (256 runs for 64 pixels of 4 samples). Test: framebuffer-fetch, "each sample of a pixel
		// drawn in part is read".
		const auto& fragmentBindings = _fragmentFunction->functionInfo().bindings;
		const bool multisampleInputs = _rasterSampleCount != VK_SAMPLE_COUNT_1_BIT && _privateDevice->sampleRateShadingEnabled() &&
			std::any_of(fragmentBindings.begin(), fragmentBindings.end(), [](const auto& binding) { return binding.type == BindingType::InputAttachment; });
		bool rewritePull = _privateDevice->pullInterpolationUsesCenterW()
			&& _fragmentFunction->functionInfo().usesExplicitInterpolation;
		std::vector<uint32_t> fragmentWords;
		shaderStage.module = _fragmentFunction->library()->fragmentModuleLinkedTo(fragmentFunctionName,
			(_meshPipeline ? _meshFunction : _vertexFunction)->functionInfo().stageInterface, clamps, multisampleInputs,
			_meshPipeline ? 2 : 1, _meshPipeline ? 3 : Iridium::resourceHeapSet, rewritePull ? &fragmentWords : nullptr);
		if (shaderStage.module == VK_NULL_HANDLE) {
			if (multisampleInputs) {
				throw std::runtime_error("The fragment function " + fragmentFunctionName + " reads a color attachment in a way that is not supported for multisampled attachments");
			}
			if (_meshPipeline) {
				throw std::runtime_error("The fragment entry point could not be placed in the mesh pipeline descriptor layout");
			}
			shaderStage.module = _fragmentFunction->library()->entryPointModule(fragmentFunctionName);
		}
		if (rewritePull && !fragmentWords.empty()) {
			std::vector<uint32_t> vertexWords;
			if (!_meshPipeline && !_tessellationStages) vertexWords = _vertexFunction->library()->words(vertexFunctionName);
			const auto& limits = _privateDevice->properties().limits;
			auto limit = std::min(limits.maxVertexOutputComponents, limits.maxFragmentInputComponents) / 4;
			if (rewritePerspectivePullInterpolation(vertexWords, vertexFunctionName, fragmentWords, fragmentFunctionName, limit)) {
				recipe->ownedModuleDevice = _privateDevice->device();
				auto create = [&](size_t stage, const auto& words) {
					VkShaderModuleCreateInfo info {};
					info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
					info.codeSize = words.size() * sizeof(words[0]);
					info.pCode = words.data();
					auto& module = recipe->ownedModules[stage];
					if (DynamicVK::vkCreateShaderModule(recipe->ownedModuleDevice, &info, nullptr, &module) != VK_SUCCESS) {
						throw std::runtime_error("Vulkan rejected the perspective interpolation interface");
					}
					return module;
				};
				stages.front().module = create(0, vertexWords);
				shaderStage.module = create(1, fragmentWords);
			}
		}
		if (rewritePull && fragmentWords.empty()) {
			throw std::runtime_error("The fragment interpolant interface could not be linked for " + fragmentFunctionName);
		}
		shaderStage.pName = fragmentFunctionName.c_str();
		shaderStage.pSpecializationInfo = _fragmentFunction->specializationInfo();
		if (auto id = _fragmentFunction->functionInfo().numSamplesSpecializationID) {
			auto& entries = recipe->fragmentSpecializationEntries;
			auto& data = recipe->fragmentSpecializationData;
			if (auto functionSpecialization = shaderStage.pSpecializationInfo) {
				entries.assign(functionSpecialization->pMapEntries, functionSpecialization->pMapEntries + functionSpecialization->mapEntryCount);
				auto words = static_cast<const uint32_t*>(functionSpecialization->pData);
				data.assign(words, words + functionSpecialization->dataSize / sizeof(uint32_t));
			}
			VkSpecializationMapEntry entry {};
			entry.constantID = *id;
			entry.offset = data.size() * sizeof(uint32_t);
			entry.size = sizeof(uint32_t);
			entries.push_back(entry);
			// a VkSampleCountFlagBits value is the count it stands for
			data.push_back(static_cast<uint32_t>(_rasterSampleCount));
			auto& specialization = recipe->fragmentSpecialization;
			specialization.mapEntryCount = entries.size();
			specialization.pMapEntries = entries.data();
			specialization.dataSize = data.size() * sizeof(uint32_t);
			specialization.pData = data.data();
			shaderStage.pSpecializationInfo = &specialization;
		}
		stages.push_back(shaderStage);
	}

	auto& vertexInputState = recipe->vertexInputState;
	vertexInputState.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertexInputState.vertexBindingDescriptionCount = _vertexBindingDescs.size();
	vertexInputState.pVertexBindingDescriptions = _vertexBindingDescs.data();
	vertexInputState.vertexAttributeDescriptionCount = _vertexAttrDescs.size();
	vertexInputState.pVertexAttributeDescriptions = _vertexAttrDescs.data();

	auto& inputAssemblyState = recipe->inputAssemblyState;
	inputAssemblyState.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;

	auto& tesselationState = recipe->tesselationState;
	tesselationState.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
	if (_tessellationStages) {
		recipe->tessellation = true;
		tesselationState.patchControlPoints = 1;
	}

	auto& viewportState = recipe->viewportState;
	viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;

	auto& rasterizationState = recipe->rasterizationState;
	rasterizationState.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	// polygonMode and depthClampEnable are set per pipeline in PipelineRecipe::create(): they have no core
	// dynamic state, so a fill mode or depth clip mode other than the default is a variant of these pipelines
	rasterizationState.lineWidth = 1.0f;

	auto& multisampleState = recipe->multisampleState;
	multisampleState.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisampleState.rasterizationSamples = _rasterSampleCount;
	multisampleState.minSampleShading = 1.0f;
	if (_fragmentFunction && (_fragmentFunction->functionInfo().stageIOFeatures
		& stageIOFeatureBit(StageIOFeature::SampleRateShading))) {
		multisampleState.sampleShadingEnable = VK_TRUE;
	}

	auto& depthStencilState = recipe->depthStencilState;
	depthStencilState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

	auto& colorBlendStates = recipe->colorBlendStates;
	for (const auto& colorInfo: _colorAttachments) {
		VkPipelineColorBlendAttachmentState tmp;
		tmp.blendEnable = colorInfo.blendingEnabled;
		tmp.srcColorBlendFactor = blendFactorToVkBlendFactor(colorInfo.sourceRGBBlendFactor);
		tmp.dstColorBlendFactor = blendFactorToVkBlendFactor(colorInfo.destinationRGBBlendFactor);
		tmp.colorBlendOp = blendOperationToVkBlendOp(colorInfo.rgbBlendOperation);
		tmp.srcAlphaBlendFactor = blendFactorToVkBlendFactor(colorInfo.sourceAlphaBlendFactor);
		tmp.dstAlphaBlendFactor = blendFactorToVkBlendFactor(colorInfo.destinationAlphaBlendFactor);
		tmp.alphaBlendOp = blendOperationToVkBlendOp(colorInfo.alphaBlendOperation);
		tmp.colorWriteMask = colorWriteMaskToVkColorComponentFlags(colorInfo.writeMask);
		if (a8UnormIsStoredAsR8(colorInfo.pixelFormat)) {
			// An A8Unorm texture is the red channel of an R8 image: what Metal blends and masks as alpha is the red of the
			// image, so the alpha equation is the color equation of the attachment and the alpha bit of the write mask is the
			// red bit (the fragment's alpha is moved into the red of the output, see OutputClamp::alphaToRed).
			// The primary source's alpha stays in its alpha and is also in its red, while a dual-source
			// secondary blend output (Index 1) is not shuffled and keeps its alpha in alpha, so Source1Color
			// factors map to Source1Alpha as well.
			tmp.srcColorBlendFactor = a8UnormAlphaFactorAsRed(tmp.srcAlphaBlendFactor);
			tmp.dstColorBlendFactor = a8UnormAlphaFactorAsRed(tmp.dstAlphaBlendFactor);
			tmp.colorBlendOp = tmp.alphaBlendOp;
			tmp.colorWriteMask = (colorInfo.writeMask & ColorWriteMask::Alpha) != ColorWriteMask::None ? VK_COLOR_COMPONENT_R_BIT : 0;
		}
		if (colorInfo.pixelFormat == PixelFormat::A8Unorm) {
			// An A8Unorm attachment has only the alpha channel, so the alpha operation is the only one that applies (the
			// colour operation of the descriptor does not reach the stored byte). Vulkan evaluates the alpha operation for
			// the alpha component, but a driver that blends an alpha-only format as a colour channel (lavapipe does) would
			// apply the colour operation: make both the alpha one. The R8 fallback above does that already.
			tmp.colorBlendOp = tmp.alphaBlendOp;
		}
		// an attachment slot without a format has nothing to write to
		if (colorInfo.pixelFormat == PixelFormat::Invalid) {
			tmp.colorWriteMask = 0;
		}
		colorBlendStates.push_back(tmp);
	}
	// as many attachments as the subpass of a render pass this pipeline draws in, which leaves out the slots
	// after its last one with a texture (see PrivateRenderCommandEncoder): the slots after the last one with a
	// pixel format, since a pipeline draws only in a pass whose textures have its formats
	for (size_t slot = _colorAttachments.size(); slot > 0 && _colorAttachments[slot - 1].pixelFormat == PixelFormat::Invalid; --slot) {
		colorBlendStates.pop_back();
	}
	auto& colorBlendState = recipe->colorBlendState;
	colorBlendState.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	colorBlendState.attachmentCount = colorBlendStates.size();
	colorBlendState.pAttachments = colorBlendStates.data();

	auto& dynamicStates = recipe->dynamicStates;
	dynamicStates = {
		VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
		VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
		VK_DYNAMIC_STATE_CULL_MODE,
		VK_DYNAMIC_STATE_FRONT_FACE,

		VK_DYNAMIC_STATE_DEPTH_BIAS,
		VK_DYNAMIC_STATE_DEPTH_BOUNDS,
		VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
		VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
		VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
		VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
		VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,

		VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
		VK_DYNAMIC_STATE_STENCIL_OP,
		VK_DYNAMIC_STATE_STENCIL_REFERENCE,
		VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
		VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,

		VK_DYNAMIC_STATE_BLEND_CONSTANTS,
		VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
	};
	if (!_meshPipeline) {
		dynamicStates.push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY);
		dynamicStates.push_back(VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE);
	}
	// the strides of all bindings are then given when the buffers are bound (core in Vulkan 1.3)
	if (_usesDynamicVertexStride) {
		dynamicStates.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE);
	}
	auto& dynamicState = recipe->dynamicState;
	dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamicState.dynamicStateCount = dynamicStates.size();
	dynamicState.pDynamicStates = dynamicStates.data();

	auto& pipelineCreateInfo = recipe->pipelineCreateInfo;
	pipelineCreateInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipelineCreateInfo.stageCount = stages.size();
	pipelineCreateInfo.pStages = stages.data();
	pipelineCreateInfo.pVertexInputState = &vertexInputState;
	pipelineCreateInfo.pInputAssemblyState = &inputAssemblyState;
	pipelineCreateInfo.pTessellationState = &tesselationState;
	pipelineCreateInfo.pViewportState = &viewportState;
	pipelineCreateInfo.pRasterizationState = &rasterizationState;
	pipelineCreateInfo.pMultisampleState = &multisampleState;
	pipelineCreateInfo.pDepthStencilState = &depthStencilState;
	pipelineCreateInfo.pColorBlendState = &colorBlendState;
	pipelineCreateInfo.pDynamicState = &dynamicState;
	pipelineCreateInfo.layout = _pipelineLayout;
	pipelineCreateInfo.renderPass = compatibleRenderPass;

	// we can set the primitive topology dynamically, but unfortunately, we can only set it for a different topology
	// in the same topology class that the pipeline was created for. this means we need up to 3 pipelines
	// (one for each topology class) rather than 5 (one for each primitive topology). A driver compiles the shaders
	// for each of them, and most pipeline states only ever draw one class of primitives (triangles), so each is made
	// when the first draw of its class asks for it (pipelineFor()), together with the other fill and depth clip modes.
	passClass.recipe = std::move(recipe);
};

std::string Indium::PrivateRenderPipelineState::timingName() const {
	if (_meshPipeline) {
		return "mesh " + (_objectFunction ? _objectFunction->name() : std::string()) + " " + _meshFunction->name() + " " +
			(_fragmentFunction ? _fragmentFunction->name() : std::string());
	}
	return "render " + _vertexFunction->name() + " " + (_fragmentFunction ? _fragmentFunction->name() : std::string());
};

const Indium::FunctionInfo& Indium::PrivateRenderPipelineState::vertexFunctionInfo() {
	if (!_vertexFunction) {
		static const FunctionInfo empty {};
		return empty;
	}
	return _vertexFunction->functionInfo();
};

const Indium::FunctionInfo& Indium::PrivateRenderPipelineState::objectFunctionInfo() {
	if (!_objectFunction) {
		static const FunctionInfo empty {};
		return empty;
	}
	return _objectFunction->functionInfo();
};

const Indium::FunctionInfo& Indium::PrivateRenderPipelineState::meshFunctionInfo() {
	if (!_meshFunction) {
		static const FunctionInfo empty {};
		return empty;
	}
	return _meshFunction->functionInfo();
};

const Indium::FunctionInfo& Indium::PrivateRenderPipelineState::fragmentFunctionInfo() {
	if (!_fragmentFunction) {
		static const FunctionInfo empty {};
		return empty;
	}
	return _fragmentFunction->functionInfo();
};

uint32_t Indium::PrivateRenderPipelineState::tessellationControlPointCount() const {
	return _tessellationStages ? _vertexFunction->functionInfo().patchControlPointCount : 0;
}

void Indium::PrivateRenderPipelineState::destroyPipelinesLocked(PassClass& passClass) {
	for (auto& pipeline: passClass.pipelines) {
		if (pipeline != VK_NULL_HANDLE) {
			DynamicVK::vkDestroyPipeline(_privateDevice->device(), pipeline, nullptr);
			pipeline = VK_NULL_HANDLE;
		}
	}
};

void Indium::PrivateRenderPipelineState::destroyVariantsLocked(PassClass& passClass) {
	for (auto& [key, pipeline]: passClass.variants) {
		if (pipeline != VK_NULL_HANDLE) {
			DynamicVK::vkDestroyPipeline(_privateDevice->device(), pipeline, nullptr);
		}
	}
	passClass.variants.clear();
	for (auto& [key, pipeline]: passClass.meshPipelines) {
		if (pipeline != VK_NULL_HANDLE) DynamicVK::vkDestroyPipeline(_privateDevice->device(), pipeline, nullptr);
	}
	passClass.meshPipelines.clear();
};

VkPipeline Indium::PrivateRenderPipelineState::pipelineFor(size_t topologyClass, bool lines, bool clamp, bool inputAttachments, VkRenderPass renderPass) {
	std::unique_lock lock(_mutex);
	auto& passClass = _passClasses[inputAttachments ? 1 : 0];

	// a mode the device cannot do is ignored, and so are the ones that mean nothing for the topology
	lines = lines && topologyClass == 2 && _privateDevice->fillModeNonSolidEnabled();
	clamp = clamp && _privateDevice->depthClampEnabled();

	if (!passClass.recipe) {
		// recreatePipeline() has not been called for this class of passes, so there is nothing to draw with
		abort();
	}

	// the default fill mode and depth clip mode of the class: the other combinations are variants of it
	VkPipeline& defaultPipeline = passClass.pipelines[topologyClass];
	if (defaultPipeline == VK_NULL_HANDLE) {
		defaultPipeline = passClass.recipe->create(*_privateDevice, topologyClass, false, false, renderPass);
		if (defaultPipeline == VK_NULL_HANDLE) {
			const auto& first = _meshPipeline ? _meshFunction : _vertexFunction;
			std::set<uint32_t> caps = first->library()->capabilities(first->name());
			if (_fragmentFunction) {
				const auto& fragCaps = _fragmentFunction->library()->capabilities(_fragmentFunction->name());
				caps.insert(fragCaps.begin(), fragCaps.end());
			}
			throw std::runtime_error(formatPipelineCreationFailure(
				timingName(), caps, _privateDevice->shaderCapabilityFeatures()));
		}
	}

	if (!lines && !clamp) {
		return defaultPipeline;
	}

	uint32_t key = static_cast<uint32_t>(topologyClass) | (lines ? 4u : 0u) | (clamp ? 8u : 0u);

	auto found = passClass.variants.find(key);
	if (found != passClass.variants.end()) {
		return found->second != VK_NULL_HANDLE ? found->second : defaultPipeline;
	}

	// a variant that cannot be made is remembered as such, and the draw uses the default pipeline
	VkPipeline variant = passClass.recipe->create(*_privateDevice, topologyClass, lines, clamp, renderPass);
	passClass.variants.emplace(key, variant);
	return variant != VK_NULL_HANDLE ? variant : defaultPipeline;
};

VkPipeline Indium::PrivateRenderPipelineState::meshPipelineFor(Size objectThreads, Size meshThreads,
	const std::unordered_map<size_t, size_t>& objectThreadgroupMemoryLengths,
	bool lines, bool clamp, bool inputAttachments, VkRenderPass renderPass) {
	if (!_meshPipeline) throw std::invalid_argument("The pipeline is not a mesh render pipeline");
	auto valid = [](Size size, size_t maximum, const Size& required, const uint32_t deviceSize[3], const char* limit) {
		if (!size.width || !size.height || !size.depth || size.width > deviceSize[0] || size.height > deviceSize[1] ||
			size.depth > deviceSize[2] || size.width * size.height * size.depth > maximum) {
			throw std::invalid_argument(std::string("The threadgroup size exceeds ") + limit);
		}
		if ((required.width || required.height || required.depth) &&
			(size.width != required.width || size.height != required.height || size.depth != required.depth)) {
			throw std::invalid_argument("The threadgroup size does not match the pipeline's required size");
		}
	};
	const auto& properties = _privateDevice->meshShaderProperties();
	if (_objectFunction) {
		size_t shared = _objectFunction->functionInfo().staticThreadgroupMemoryLength;
		for (const auto& [index, length]: objectThreadgroupMemoryLengths) {
			if (length > properties.maxTaskSharedMemorySize - std::min(shared,
				static_cast<size_t>(properties.maxTaskSharedMemorySize))) {
				throw std::invalid_argument("The object threadgroup memory exceeds maxTaskSharedMemorySize");
			}
			shared += length;
		}
	}
	if (_objectFunction) {
		valid(objectThreads, _maxTotalThreadsPerObjectThreadgroup, _requiredThreadsPerObjectThreadgroup,
			properties.maxTaskWorkGroupSize, "maxTaskWorkGroupSize or maxTaskWorkGroupInvocations");
	}
	valid(meshThreads, _maxTotalThreadsPerMeshThreadgroup, _requiredThreadsPerMeshThreadgroup,
		properties.maxMeshWorkGroupSize, "maxMeshWorkGroupSize or maxMeshWorkGroupInvocations");

	std::vector<uint32_t> key {
		static_cast<uint32_t>(objectThreads.width), static_cast<uint32_t>(objectThreads.height), static_cast<uint32_t>(objectThreads.depth),
		static_cast<uint32_t>(meshThreads.width), static_cast<uint32_t>(meshThreads.height), static_cast<uint32_t>(meshThreads.depth),
		lines ? 1u : 0u, clamp ? 1u : 0u,
	};
	std::vector<std::pair<size_t, size_t>> sortedMemory(objectThreadgroupMemoryLengths.begin(), objectThreadgroupMemoryLengths.end());
	std::sort(sortedMemory.begin(), sortedMemory.end());
	for (const auto& [index, length]: sortedMemory) {
		key.push_back(static_cast<uint32_t>(index));
		key.push_back(static_cast<uint32_t>(std::min<size_t>(length, UINT32_MAX)));
	}

	std::unique_lock lock(_mutex);
	auto& passClass = _passClasses[inputAttachments ? 1 : 0];
	if (!passClass.recipe) abort();
	if (auto found = passClass.meshPipelines.find(key); found != passClass.meshPipelines.end()) return found->second;
	lines = lines && _privateDevice->fillModeNonSolidEnabled();
	clamp = clamp && _privateDevice->depthClampEnabled();
	auto pipeline = passClass.recipe->createMesh(*_privateDevice, _objectFunction, _meshFunction, objectThreads,
		meshThreads, objectThreadgroupMemoryLengths, lines, clamp, renderPass);
	if (pipeline == VK_NULL_HANDLE) {
		std::set<uint32_t> caps;
		for (const auto& function: { _objectFunction, _meshFunction, _fragmentFunction }) {
			if (!function) continue;
			const auto& stageCaps = function->library()->capabilities(function->name());
			caps.insert(stageCaps.begin(), stageCaps.end());
		}
		throw std::runtime_error(formatPipelineCreationFailure(timingName(), caps, _privateDevice->shaderCapabilityFeatures()));
	}
	passClass.meshPipelines.emplace(std::move(key), pipeline);
	return pipeline;
};
