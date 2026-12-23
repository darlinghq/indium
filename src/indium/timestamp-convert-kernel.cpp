// Copyright (C) 2026 Lubos Dolezel
#include <indium/timestamp-convert-kernel.private.hpp>
#include <indium/device.private.hpp>

#include "timestamp-convert-spv.hpp"

#include <cmath>
#include <stdexcept>

namespace {
	// the layout of the shader's push constants
	struct Params {
		uint32_t source[2];
		uint32_t destination[2];
		uint32_t factor[2];
		uint32_t mask[2];
		uint32_t count;
	};

	void split(uint64_t value, uint32_t (&words)[2]) {
		words[0] = static_cast<uint32_t>(value);
		words[1] = static_cast<uint32_t>(value >> 32);
	}
}

Indium::TimestampConvertKernel::TimestampConvertKernel(PrivateDevice& device):
	_device(device.device())
{
	try {
		VkPushConstantRange pushRange {};
		pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		pushRange.size = sizeof(Params);

		VkPipelineLayoutCreateInfo layoutInfo {};
		layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		layoutInfo.pushConstantRangeCount = 1;
		layoutInfo.pPushConstantRanges = &pushRange;
		if (DynamicVK::vkCreatePipelineLayout(_device, &layoutInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the pipeline layout of the timestamp conversion kernel");
		}

		VkShaderModuleCreateInfo moduleInfo {};
		moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		moduleInfo.codeSize = sizeof(timestampConvertSpirv);
		moduleInfo.pCode = timestampConvertSpirv;
		if (DynamicVK::vkCreateShaderModule(_device, &moduleInfo, nullptr, &_module) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the shader module of the timestamp conversion kernel");
		}

		VkComputePipelineCreateInfo pipelineInfo {};
		pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		pipelineInfo.stage.module = _module;
		pipelineInfo.stage.pName = "main";
		pipelineInfo.layout = _pipelineLayout;
		if (device.createComputePipeline(pipelineInfo, &_pipeline) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the pipeline of the timestamp conversion kernel");
		}
	} catch (...) {
		// the destructor does not run for a constructor that throws
		DynamicVK::vkDestroyPipeline(_device, _pipeline, nullptr);
		DynamicVK::vkDestroyShaderModule(_device, _module, nullptr);
		DynamicVK::vkDestroyPipelineLayout(_device, _pipelineLayout, nullptr);
		throw;
	}
};

Indium::TimestampConvertKernel::~TimestampConvertKernel() {
	DynamicVK::vkDestroyPipeline(_device, _pipeline, nullptr);
	DynamicVK::vkDestroyShaderModule(_device, _module, nullptr);
	DynamicVK::vkDestroyPipelineLayout(_device, _pipelineLayout, nullptr);
};

void Indium::TimestampConvertKernel::record(VkCommandBuffer commandBuffer, uint64_t source, uint64_t destination, uint32_t count, double period, uint32_t validBits) {
	Params params {};
	split(source, params.source);
	split(destination, params.destination);
	split(static_cast<uint64_t>(std::llround(period * 4294967296.0)), params.factor);
	split(validBits >= 64 ? ~0ull : ((1ull << validBits) - 1), params.mask);
	params.count = count;

	DynamicVK::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, _pipeline);
	DynamicVK::vkCmdPushConstants(commandBuffer, _pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
	DynamicVK::vkCmdDispatch(commandBuffer, (count + 63) / 64, 1, 1);
};
