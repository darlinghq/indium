// Copyright (C) 2026 Lubos Dolezel
#include <indium/multisample-readback-kernel.private.hpp>
#include <indium/device.private.hpp>

#include "multisample-readback-spv.hpp"

#include <stdexcept>

Indium::MultisampleReadbackKernel::MultisampleReadbackKernel(PrivateDevice& device):
	_device(device.device())
{
	try {
		VkDescriptorSetLayoutBinding bindings[2] {};
		bindings[0].binding = 0;
		bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		bindings[0].descriptorCount = 1;
		bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings[1].binding = 1;
		bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[1].descriptorCount = 1;
		bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

		VkDescriptorSetLayoutCreateInfo setLayoutInfo {};
		setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		setLayoutInfo.bindingCount = 2;
		setLayoutInfo.pBindings = bindings;
		if (DynamicVK::vkCreateDescriptorSetLayout(_device, &setLayoutInfo, nullptr, &_setLayout) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the descriptor set layout of the multisample readback kernel");
		}

		VkPushConstantRange pushRange {};
		pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		pushRange.offset = 0;
		pushRange.size = 5 * sizeof(uint32_t);

		VkPipelineLayoutCreateInfo layoutInfo {};
		layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		layoutInfo.setLayoutCount = 1;
		layoutInfo.pSetLayouts = &_setLayout;
		layoutInfo.pushConstantRangeCount = 1;
		layoutInfo.pPushConstantRanges = &pushRange;
		if (DynamicVK::vkCreatePipelineLayout(_device, &layoutInfo, nullptr, &_pipelineLayout) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the pipeline layout of the multisample readback kernel");
		}

		VkShaderModuleCreateInfo moduleInfo {};
		moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		moduleInfo.codeSize = sizeof(multisampleReadbackSpirv);
		moduleInfo.pCode = multisampleReadbackSpirv;
		if (DynamicVK::vkCreateShaderModule(_device, &moduleInfo, nullptr, &_module) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the shader module of the multisample readback kernel");
		}

		VkComputePipelineCreateInfo pipelineInfo {};
		pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		pipelineInfo.stage.module = _module;
		pipelineInfo.stage.pName = "main";
		pipelineInfo.layout = _pipelineLayout;
		if (device.createComputePipeline(pipelineInfo, &_pipeline) != VK_SUCCESS) {
			throw std::runtime_error("Cannot create the pipeline of the multisample readback kernel");
		}
	} catch (...) {
		// the destructor does not run for a constructor that throws
		DynamicVK::vkDestroyPipeline(_device, _pipeline, nullptr);
		DynamicVK::vkDestroyShaderModule(_device, _module, nullptr);
		DynamicVK::vkDestroyPipelineLayout(_device, _pipelineLayout, nullptr);
		DynamicVK::vkDestroyDescriptorSetLayout(_device, _setLayout, nullptr);
		throw;
	}
};

Indium::MultisampleReadbackKernel::~MultisampleReadbackKernel() {
	DynamicVK::vkDestroyPipeline(_device, _pipeline, nullptr);
	DynamicVK::vkDestroyShaderModule(_device, _module, nullptr);
	DynamicVK::vkDestroyPipelineLayout(_device, _pipelineLayout, nullptr);
	DynamicVK::vkDestroyDescriptorSetLayout(_device, _setLayout, nullptr);
};

void Indium::MultisampleReadbackKernel::record(VkCommandBuffer commandBuffer, VkDescriptorSet set, VkImageView view, VkBuffer buffer, VkDeviceSize bufferOffset,
	uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t sampleCount)
{
	VkDescriptorImageInfo imageInfo {};
	imageInfo.imageView = view;
	imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

	VkDescriptorBufferInfo bufferInfo {};
	bufferInfo.buffer = buffer;
	bufferInfo.offset = bufferOffset;
	bufferInfo.range = static_cast<VkDeviceSize>(width) * height * sampleCount * sizeof(float);

	VkWriteDescriptorSet writes[2] {};
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].dstSet = set;
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	writes[0].pImageInfo = &imageInfo;
	writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[1].dstSet = set;
	writes[1].dstBinding = 1;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[1].pBufferInfo = &bufferInfo;
	DynamicVK::vkUpdateDescriptorSets(_device, 2, writes, 0, nullptr);

	const uint32_t params[5] = { x, y, width, height, sampleCount };
	DynamicVK::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, _pipeline);
	DynamicVK::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, _pipelineLayout, 0, 1, &set, 0, nullptr);
	DynamicVK::vkCmdPushConstants(commandBuffer, _pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
	DynamicVK::vkCmdDispatch(commandBuffer, (width + 7) / 8, (height + 7) / 8, 1);
};
