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
	if (_fragmentFunction && _fragmentFunction->functionInfo().writesStencilUnsupported) {
		throw std::runtime_error("The fragment function writes the stencil reference, which this device cannot do (it has no VK_EXT_shader_stencil_export)");
	}
	auto checkStageIO = [&](const std::shared_ptr<PrivateFunction>& function) {
		if (!function) return;
		auto missing = function->functionInfo().unsupportedStageIOFeatures;
		auto needs = [&](StageIOFeature feature) { return (missing & stageIOFeatureBit(feature)) != 0; };
		if (needs(StageIOFeature::Layer)) {
			throw std::runtime_error("The function " + function->name() + " uses layered output, which this device cannot do (shaderOutputLayer is not supported)");
		}
		if (needs(StageIOFeature::ViewportIndex)) {
			if (!_privateDevice->shaderOutputViewportIndexEnabled()) {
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
	};
	checkStageIO(_vertexFunction);
	checkStageIO(_fragmentFunction);

	// the descriptor set limits apply to the sets of both stages together
	if (hasResourceArrays(_vertexFunction->functionInfo()) || (_fragmentFunction && hasResourceArrays(_fragmentFunction->functionInfo()))) {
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
	auto setLayouts = pipelineSetLayouts(*_privateDevice, _descriptorSetLayouts.layouts.data(), _descriptorSetLayouts.layouts.size(), _usesResourceHeap);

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
			0, sizeof(uint64_t) });
	}
	layoutCreateInfo.pushConstantRangeCount = pushRanges.size();
	layoutCreateInfo.pPushConstantRanges = pushRanges.data();

	if (DynamicVK::vkCreatePipelineLayout(_privateDevice->device(), &layoutCreateInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
		abort();
	}
};

// Everything vkCreateGraphicsPipelines takes by pointer lives here, so that it outlives recreatePipeline() and a
// variant can be created from it later. The members are only ever assigned to after construction, never moved.
struct Indium::PrivateRenderPipelineState::PipelineRecipe {
	std::string vertexFunctionName;
	std::string fragmentFunctionName;
	std::vector<VkPipelineShaderStageCreateInfo> stages;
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
	vertexFunctionName = _vertexFunction->name();
	if (_fragmentFunction) {
		fragmentFunctionName = _fragmentFunction->name();
	}
	auto& stages = recipe->stages;

	VkPipelineShaderStageCreateInfo shaderStage {};
	shaderStage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;

	if (_tessellationStages) {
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
		shaderStage.module = _vertexFunction->library()->shaderModule();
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
		shaderStage.module = _fragmentFunction->library()->fragmentModuleLinkedTo(fragmentFunctionName, _vertexFunction->functionInfo().stageInterface, clamps, multisampleInputs);
		if (shaderStage.module == VK_NULL_HANDLE) {
			if (multisampleInputs) {
				throw std::runtime_error("The fragment function " + fragmentFunctionName + " reads a color attachment in a way that is not supported for multisampled attachments");
			}
			shaderStage.module = _fragmentFunction->library()->shaderModule();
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
		VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
		VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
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
	return "render " + _vertexFunction->name() + " " + (_fragmentFunction ? _fragmentFunction->name() : std::string());
};

const Indium::FunctionInfo& Indium::PrivateRenderPipelineState::vertexFunctionInfo() {
	return _vertexFunction->functionInfo();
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
			std::set<uint32_t> caps = _vertexFunction->library()->capabilities();
			if (_fragmentFunction) {
				const auto& fragCaps = _fragmentFunction->library()->capabilities();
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
