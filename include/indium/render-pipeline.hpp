#pragma once

#include <indium/base.hpp>
#include <indium/types.hpp>
#include <indium/library.hpp>
#include <indium/vertex-descriptor.hpp>
#include <indium/pipeline.hpp>
#include <indium/binary-archive.hpp>
#include <indium/linked-functions.hpp>
#include <indium/function-table.hpp>

#include <memory>
#include <optional>
#include <unordered_map>

namespace Indium {
	class Device;
	class Library;
	class RenderCommandEncoder;

	struct RenderPipelineColorAttachmentDescriptor {
		ColorWriteMask writeMask = ColorWriteMask::All;
		PixelFormat pixelFormat;
		bool blendingEnabled = false;
		BlendFactor sourceRGBBlendFactor = BlendFactor::One;
		BlendFactor destinationRGBBlendFactor = BlendFactor::Zero;
		BlendOperation rgbBlendOperation = BlendOperation::Add;
		BlendFactor sourceAlphaBlendFactor = BlendFactor::One;
		BlendFactor destinationAlphaBlendFactor = BlendFactor::Zero;
		BlendOperation alphaBlendOperation = BlendOperation::Add;
	};

	struct RenderPipelineDescriptor {
		std::shared_ptr<Function> vertexFunction = nullptr;
		std::shared_ptr<Function> fragmentFunction = nullptr;
		size_t maxVertexCallStackDepth = 1;
		size_t maxFragmentCallStackDepth = 1;
		std::optional<VertexDescriptor> vertexDescriptor;
		std::unordered_map<size_t, PipelineBufferDescriptor> vertexBuffers;
		std::unordered_map<size_t, PipelineBufferDescriptor> fragmentBuffers;
		// XXX: this should probably be an unordered_map, too
		std::vector<RenderPipelineColorAttachmentDescriptor> colorAttachments;
		PixelFormat depthAttachmentPixelFormat = PixelFormat::Invalid;
		PixelFormat stencilAttachmentPixelFormat = PixelFormat::Invalid;
		bool alphaToCoverageEnabled = false;
		bool alphaToOneEnabled = false;
		bool rasterizationEnabled = true;
		PrimitiveTopologyClass inputPrimitiveTopology = PrimitiveTopologyClass::Unspecified;
		size_t rasterSampleCount = 1;
		size_t maxTessellationFactor = 16;
		bool tessellationFactorScaleEnabled = false;
		TessellationFactorFormat tessellationFactorFormat = TessellationFactorFormat::Half;
		TessellationControlPointIndexType tessellationControlPointIndexType = TessellationControlPointIndexType::None;
		TessellationFactorStepFunction tessellationFactorStepFunction = TessellationFactorStepFunction::Constant;
		Winding tessellationOutputWindingOrder = Winding::Clockwise;
		TessellationPartitionMode tessellationPartitionMode = TessellationPartitionMode::Pow2;
		bool supportIndirectCommandBuffers;
		size_t maxVertexAmplificationCount;
		bool supportAddingVertexBinaryFunctions;
		bool supportAddingFragmentBinaryFunctions;
		std::vector<std::shared_ptr<BinaryArchive>> binaryArchives;
		std::vector<std::shared_ptr<Library>> vertexPreloadedLibraries;
		std::vector<std::shared_ptr<Library>> fragmentPreloadedLibraries;
		std::shared_ptr<LinkedFunctions> vertexLinkedFunctions;
		std::shared_ptr<LinkedFunctions> fragmentLinkedFunctions;
	};

	struct TileRenderPipelineDescriptor {
		std::shared_ptr<Function> tileFunction;
		std::unordered_map<size_t, PipelineBufferDescriptor> tileBuffers;
		std::vector<PixelFormat> colorAttachments;
		size_t rasterSampleCount = 1;
		bool threadgroupSizeMatchesTileSize = false;
		size_t maxTotalThreadsPerThreadgroup = 0;
		Size requiredThreadsPerThreadgroup { 0, 0, 0 };
	};

	struct MeshRenderPipelineDescriptor {
		std::shared_ptr<Function> objectFunction;
		std::shared_ptr<Function> meshFunction;
		std::shared_ptr<Function> fragmentFunction;
		size_t maxTotalThreadsPerObjectThreadgroup = 0;
		size_t maxTotalThreadsPerMeshThreadgroup = 0;
		bool objectThreadgroupSizeIsMultipleOfThreadExecutionWidth = false;
		bool meshThreadgroupSizeIsMultipleOfThreadExecutionWidth = false;
		size_t payloadMemoryLength = 0;
		size_t maxTotalThreadgroupsPerMeshGrid = 0;
		std::unordered_map<size_t, PipelineBufferDescriptor> objectBuffers;
		std::unordered_map<size_t, PipelineBufferDescriptor> meshBuffers;
		std::unordered_map<size_t, PipelineBufferDescriptor> fragmentBuffers;
		std::vector<RenderPipelineColorAttachmentDescriptor> colorAttachments;
		PixelFormat depthAttachmentPixelFormat = PixelFormat::Invalid;
		PixelFormat stencilAttachmentPixelFormat = PixelFormat::Invalid;
		size_t rasterSampleCount = 1;
		bool alphaToCoverageEnabled = false;
		bool alphaToOneEnabled = false;
		bool rasterizationEnabled = true;
		size_t maxVertexAmplificationCount = 1;
		bool supportIndirectCommandBuffers = false;
		Size requiredThreadsPerObjectThreadgroup {};
		Size requiredThreadsPerMeshThreadgroup {};
	};

	class RenderPipelineState {
	public:
		virtual ~RenderPipelineState() = 0;

		virtual std::shared_ptr<Device> device() = 0;

		/**
		 * The handle of `function` for the stage `stage` (Vertex or Fragment), or nullptr when it is not one of that
		 * stage's linked functions (not private ones).
		 */
		virtual std::shared_ptr<FunctionHandle> functionHandle(std::shared_ptr<Function> function, RenderStages stage) = 0;
		/** A table of `descriptor.functionCount` entries that name no function yet, for the stage `stage`. */
		virtual std::shared_ptr<VisibleFunctionTable> newVisibleFunctionTable(const VisibleFunctionTableDescriptor& descriptor, RenderStages stage) = 0;
		virtual bool isTilePipeline() const { return false; }
		virtual size_t tileImageblockSampleLength() const { return 0; }
		virtual size_t tileImageblockMemoryLength(Size dimensions) const { return 0; }

		INDIUM_PROPERTY_READONLY(size_t, m, M,axTotalThreadsPerThreadgroup);
		INDIUM_PROPERTY_READONLY(bool, t, T,hreadgroupSizeMatchesTileSize);
		INDIUM_PROPERTY_READONLY(size_t, i, I,mageblockSampleLength);
		INDIUM_PROPERTY_READONLY(size_t, i, I,mageblockMemoryLength);
		INDIUM_PROPERTY_READONLY(bool, s, S,upportIndirectCommandBuffers);
		INDIUM_PROPERTY_READONLY(size_t, m, M,axTotalThreadsPerObjectThreadgroup);
		INDIUM_PROPERTY_READONLY(size_t, m, M,axTotalThreadsPerMeshThreadgroup);
		INDIUM_PROPERTY_READONLY(size_t, o, O,bjectThreadExecutionWidth);
		INDIUM_PROPERTY_READONLY(size_t, m, M,eshThreadExecutionWidth);
		INDIUM_PROPERTY_READONLY(size_t, m, M,axTotalThreadgroupsPerMeshGrid);
		INDIUM_PROPERTY_READONLY(Size, r, R,equiredThreadsPerObjectThreadgroup);
		INDIUM_PROPERTY_READONLY(Size, r, R,equiredThreadsPerMeshThreadgroup);
	};
};
