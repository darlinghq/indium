// Copyright (C) 2026 Lubos Dolezel
#pragma once

#include <indium/library.private.hpp>
#include <indium/render-pipeline.hpp>

#include <vulkan/vulkan.h>

#include <array>
#include <memory>

namespace Indium {
	// The draw address follows the two graphics texture-flag ranges.
	constexpr uint32_t tessellationDrawAddressOffset = 64;

	struct TessellationDrawMetadata {
		struct VertexBuffer {
			uint64_t address = 0;
			uint32_t stride = 0;
			uint32_t length = 0;
		};
		std::array<VertexBuffer, 31> vertexBuffers {};
		uint64_t factorAddress = 0;
		uint64_t patchIndexAddress = 0;
		uint64_t controlPointIndexAddress = 0;
		uint64_t patchIndexLength = 0;
		uint64_t controlPointIndexLength = 0;
		uint32_t factorInstanceStride = 0;
		float factorScale = 1.0f;
		uint32_t patchStart = 0;
		uint32_t baseInstance = 0;
	};

	class TessellationStages {
	public:
		TessellationStages(std::shared_ptr<PrivateDevice> device, const PrivateFunction& function,
			const RenderPipelineDescriptor& descriptor);
		~TessellationStages();

		VkShaderModule vertexModule() const { return _vertexModule; }
		VkShaderModule controlModule() const { return _controlModule; }
		uint32_t controlPointCount() const { return _controlPointCount; }

	private:
		std::shared_ptr<PrivateDevice> _device;
		VkShaderModule _vertexModule = VK_NULL_HANDLE;
		VkShaderModule _controlModule = VK_NULL_HANDLE;
		uint32_t _controlPointCount = 0;
	};
}
