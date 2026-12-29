// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/compute-pipeline.private.hpp>
#include <indium/render-pipeline.hpp>

namespace Indium {
	class PrivateDevice;

	class PrivateTileRenderPipelineState: public RenderPipelineState {
	private:
		std::shared_ptr<PrivateDevice> _privateDevice;
		std::shared_ptr<PrivateComputePipelineState> _computePipeline;
		std::vector<PixelFormat> _colorAttachments;
		VkFormatFeatureFlags2 _storageRequirements = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;
		size_t _sampleLength = 0;

	public:
		PrivateTileRenderPipelineState(std::shared_ptr<PrivateDevice> device, const TileRenderPipelineDescriptor& descriptor);
		virtual ~PrivateTileRenderPipelineState();

		virtual std::shared_ptr<Device> device() override;
		virtual std::shared_ptr<FunctionHandle> functionHandle(std::shared_ptr<Function>, RenderStages) override;
		virtual std::shared_ptr<VisibleFunctionTable> newVisibleFunctionTable(const VisibleFunctionTableDescriptor&, RenderStages) override;
		virtual bool isTilePipeline() const override { return true; }
		virtual size_t tileImageblockSampleLength() const override { return _sampleLength; }
		virtual size_t tileImageblockMemoryLength(Size dimensions) const override;

		std::shared_ptr<PrivateComputePipelineState> computePipeline() const { return _computePipeline; }
		const std::vector<PixelFormat>& colorAttachments() const { return _colorAttachments; }
		VkFormatFeatureFlags2 storageRequirements() const { return _storageRequirements; }
	};
}
