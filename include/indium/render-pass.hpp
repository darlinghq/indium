#pragma once

#include <memory>
#include <vector>
#include <optional>
#include <unordered_map>

#include <indium/buffer.hpp>
#include <indium/base.hpp>
#include <indium/counter.hpp>
#include <indium/rasterization-rate.hpp>
#include <indium/types.hpp>
#include <indium/texture.hpp>

namespace Indium {
	struct RenderPassAttachmentDescriptor {
		std::shared_ptr<Texture> texture;
		size_t level = 0;
		size_t slice = 0;
		size_t depthPlane = 0;
		std::shared_ptr<Texture> resolveTexture;
		size_t resolveLevel = 0;
		size_t resolveSlice = 0;
		size_t resolveDepthPlane = 0;
		LoadAction loadAction = LoadAction::Default;
		StoreAction storeAction = StoreAction::Default;
		StoreActionOptions storeActionOptions = StoreActionOptions::None;
	};

	struct ClearColor {
		ClearColor() {};
		ClearColor(double _red, double _green, double _blue, double _alpha):
			red(_red),
			green(_green),
			blue(_blue),
			alpha(_alpha)
			{};

		double red = 0;
		double green = 0;
		double blue = 0;
		double alpha = 1;
	};

	struct RenderPassColorAttachmentDescriptor: public RenderPassAttachmentDescriptor {
		ClearColor clearColor;
	};

	struct RenderPassDepthAttachmentDescriptor: public RenderPassAttachmentDescriptor {
		double clearDepth = 1.0;
		MultisampleDepthResolveFilter depthResolveFilter = MultisampleDepthResolveFilter::Sample0;
	};

	struct RenderPassStencilAttachmentDescriptor: public RenderPassAttachmentDescriptor {
		uint32_t clearStencil = 0;
		MultisampleStencilResolveFilter stencilResolveFilter = MultisampleStencilResolveFilter::Sample0;
	};

	struct RenderPassSampleBufferAttachmentDescriptor {
		std::shared_ptr<CounterSampleBuffer> sampleBuffer;
		size_t startOfVertexSampleIndex = counterDontSample;
		size_t endOfVertexSampleIndex = counterDontSample;
		size_t startOfFragmentSampleIndex = counterDontSample;
		size_t endOfFragmentSampleIndex = counterDontSample;
	};

	struct RenderPassDescriptor {
		std::vector<RenderPassColorAttachmentDescriptor> colorAttachments;
		std::optional<RenderPassDepthAttachmentDescriptor> depthAttachment;
		std::optional<RenderPassStencilAttachmentDescriptor> stencilAttachment;
		std::shared_ptr<Buffer> visibilityResultBuffer;
		size_t renderTargetArrayLength = 0;
		size_t imageblockSampleLength = 0;
		size_t threadgroupMemoryLength = 0;
		size_t tileWidth = 0;
		size_t tileHeight = 0;
		size_t defaultRasterSampleCount = 0;
		size_t renderTargetWidth = 0;
		size_t renderTargetHeight = 0;
		std::shared_ptr<RasterizationRateMap> rasterizationRateMap;
		std::unordered_map<size_t, RenderPassSampleBufferAttachmentDescriptor> sampleBufferAttachments;
		std::vector<SamplePosition> samplePositions;
	};
};
