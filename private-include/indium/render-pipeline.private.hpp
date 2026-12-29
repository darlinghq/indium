#pragma once

#include <indium/render-pipeline.hpp>
#include <indium/pipeline.private.hpp>

#include <vulkan/vulkan.h>

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

namespace Indium {
	class PrivateDevice;
	class PrivateFunction;
	class TessellationStages;
	struct FunctionInfo;

	/**
	 * Maps a blend factor from a Metal A8Unorm attachment's alpha blend equation to the equivalent factor
	 * for the color equation on the red channel of the R8 fallback image.
	 */
	inline VkBlendFactor a8UnormAlphaFactorAsRed(VkBlendFactor factor) {
		switch (factor) {
			case VK_BLEND_FACTOR_DST_ALPHA: return VK_BLEND_FACTOR_DST_COLOR;
			case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
			case VK_BLEND_FACTOR_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_ONE;
			case VK_BLEND_FACTOR_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
			case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
			case VK_BLEND_FACTOR_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_ALPHA;
			case VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
			default: return factor;
		}
	}

	class PrivateRenderPipelineState: public RenderPipelineState {
		private:
			std::vector<RenderPipelineColorAttachmentDescriptor> _colorAttachments;
			PrimitiveTopologyClass _primitiveTopology;
			VkSampleCountFlagBits _rasterSampleCount;
			std::shared_ptr<PrivateFunction> _vertexFunction;
			std::shared_ptr<PrivateFunction> _objectFunction;
			std::shared_ptr<PrivateFunction> _meshFunction;
			std::shared_ptr<PrivateFunction> _fragmentFunction;
			bool _meshPipeline = false;
			std::optional<VertexDescriptor> _vertexDescriptor;
			std::shared_ptr<LinkedFunctions> _vertexLinkedFunctions;
			std::shared_ptr<LinkedFunctions> _fragmentLinkedFunctions;
			std::unique_ptr<TessellationStages> _tessellationStages;
			TessellationPartitionMode _tessellationPartitionMode = TessellationPartitionMode::Pow2;
			Winding _tessellationOutputWindingOrder = Winding::Clockwise;

			std::vector<VkVertexInputBindingDescription> _vertexBindingDescs;
			std::vector<VkVertexInputAttributeDescription> _vertexAttrDescs;

			// Everything vkCreateGraphicsPipelines needs, kept so that the variants for the other fill and
			// depth clip modes can be created when a draw first asks for them.
			struct PipelineRecipe;
			using PipelineArray = std::array<VkPipeline, 3>;

			// A pipeline is only valid in render passes that are compatible with the one it was created for, and
			// render pass compatibility includes the input attachment references (Vulkan, "Render Pass
			// Compatibility"). A pass either has them (it is one a fragment function that reads color attachments
			// runs in, see PrivateRenderCommandEncoder::enableInputAttachments()) or has none, so there are two
			// classes of passes, and the pipelines of each are made for a pass of that class, when it is first used.
			struct PassClass {
				std::shared_ptr<PipelineRecipe> recipe;
				PipelineArray pipelines {};
				std::map<uint32_t, VkPipeline> variants;
				std::map<std::vector<uint32_t>, VkPipeline> meshPipelines;
			};
			std::array<PassClass, 2> _passClasses;
			std::mutex _mutex;

			void destroyVariantsLocked(PassClass& passClass);
			void destroyPipelinesLocked(PassClass& passClass);

		public:
			PrivateRenderPipelineState(std::shared_ptr<PrivateDevice> device, const RenderPipelineDescriptor& descriptor);
			PrivateRenderPipelineState(std::shared_ptr<PrivateDevice> device, const MeshRenderPipelineDescriptor& descriptor);
			~PrivateRenderPipelineState();

			virtual std::shared_ptr<Device> device() override;
			virtual std::shared_ptr<FunctionHandle> functionHandle(std::shared_ptr<Function> function, RenderStages stage) override;
			virtual std::shared_ptr<VisibleFunctionTable> newVisibleFunctionTable(const VisibleFunctionTableDescriptor& descriptor, RenderStages stage) override;

			// TODO: see if we can take advantage of Vulkan render pass compatibility
			//       and create a dummy render pass using the information we're given
			//       (which does not include e.g. load and store ops).
			//       if so, we would always be able to create the pipeline immediately
			//       in the constructor.
			void recreatePipeline(VkRenderPass compatibleRenderPass, bool force, bool inputAttachments = false);

			/**
			 * The pipeline for a topology class (0 points, 1 lines, 2 triangles) with the given per-draw
			 * rasterization state: `lines` rasterizes triangles as lines (it only means something for the
			 * triangle class) and `clamp` clamps depth to the viewport range instead of clipping. Each pipeline
			 * is created the first time it is asked for, for a pass compatible with `renderPass`, which has to be
			 * the pass the draw is made in. A device that lacks the Vulkan feature behind a mode ignores it.
			 */
			VkPipeline pipelineFor(size_t topologyClass, bool lines, bool clamp, bool inputAttachments, VkRenderPass renderPass);
			VkPipeline meshPipelineFor(Size objectThreads, Size meshThreads,
				const std::unordered_map<size_t, size_t>& objectThreadgroupMemoryLengths,
				bool lines, bool clamp, bool inputAttachments, VkRenderPass renderPass);

			/** "render <vertex function> <fragment function>", the name pipeline timing reports. */
			std::string timingName() const;

			const FunctionInfo& vertexFunctionInfo();
			const FunctionInfo& objectFunctionInfo();
			const FunctionInfo& meshFunctionInfo();
			const FunctionInfo& fragmentFunctionInfo();
			bool tessellation() const { return _tessellationStages != nullptr; }
			uint32_t tessellationControlPointCount() const;
			const std::optional<VertexDescriptor>& vertexDescriptor() const { return _vertexDescriptor; }
			bool meshPipeline() const { return _meshPipeline; }
			bool hasObjectFunction() const { return !!_objectFunction; }
			size_t fragmentResourceIndex() const { return _meshPipeline ? 2 : 1; }
			size_t descriptorSetCount() const { return _meshPipeline ? 3 : 2; }

			INDIUM_PROPERTY_READONLY_OBJECT(PrivateDevice, p, P,rivateDevice);

			// one for each topology class
			INDIUM_PROPERTY(VkPipelineLayout, p, P,ipelineLayout) = VK_NULL_HANDLE;

			// whether any binding's stride is set per draw
			INDIUM_PROPERTY_READONLY(bool, u,U,sesDynamicVertexStride) = false;

			// whether a function reads textures or samplers from the resource heap, whose set the layout has (see pipelineSetLayouts)
			INDIUM_PROPERTY_READONLY(bool, u,U,sesResourceHeap) = false;

			INDIUM_PROPERTY_REF(DescriptorSetLayouts<3>, d, D,escriptorSetLayouts);

			// the Metal buffer index of each vertex buffer binding, in binding order
			INDIUM_PROPERTY_READONLY_REF(std::vector<size_t>, v,V,ertexInputBindings);

			// for each binding: whether the device's zero-filled buffer can stand in for it when the
			// application binds nothing (see VertexInputPlan::Binding::fallbackSafe)
			INDIUM_PROPERTY_READONLY_REF(std::vector<bool>, v,V,ertexInputFallbackSafe);

			// for each binding: its static stride, or vertexStrideDynamic
			INDIUM_PROPERTY_READONLY_REF(std::vector<size_t>, v,V,ertexInputStrides);

			// for each binding: the bytes its attributes reach, which a dynamic stride must cover (Vulkan allows
			// no smaller one but zero)
			INDIUM_PROPERTY_READONLY_REF(std::vector<size_t>, v,V,ertexInputExtents);
	};
};
