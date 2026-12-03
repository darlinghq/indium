#pragma once

#include <indium/library.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <array>

namespace Indium {
	template<size_t count>
	struct DescriptorSetLayouts {
	private:
		INDIUM_PREVENT_COPY(DescriptorSetLayouts);

	public:
		std::array<VkDescriptorSetLayout, count> layouts;
		std::shared_ptr<PrivateDevice> privateDevice;

		DescriptorSetLayouts(std::shared_ptr<PrivateDevice> device):
			privateDevice(device)
		{
			for (size_t i = 0; i < layouts.size(); ++i) {
				layouts[i] = VK_NULL_HANDLE;
			}
		};

		~DescriptorSetLayouts() {
			for (size_t i = 0; i < layouts.size(); ++i) {
				if (layouts[i] == VK_NULL_HANDLE) {
					continue;
				}
				DynamicVK::vkDestroyDescriptorSetLayout(privateDevice->device(), layouts[i], nullptr);
			}
		};

		void processFunction(std::shared_ptr<PrivateFunction> function, size_t layoutIndex) {
			std::vector<VkDescriptorSetLayoutBinding> bindings;

			if (function) {
				bool needUBO = false;

				for (const auto bindingInfo: function->functionInfo().bindings) {
					if (bindingInfo.type == BindingType::Buffer) {
						needUBO = true;
					} else if (bindingInfo.type == BindingType::Texture) {
						auto& binding = bindings.emplace_back();
						binding.binding = bindingInfo.internalIndex;
						binding.descriptorType = textureDescriptorType(bindingInfo);
						binding.descriptorCount = 1;
						binding.stageFlags = functionTypeToVkShaderStageFlags(function->functionInfo().functionType);
					} else if (bindingInfo.type == BindingType::InputAttachment) {
						auto& binding = bindings.emplace_back();
						binding.binding = bindingInfo.internalIndex;
						binding.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
						binding.descriptorCount = 1;
						binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
					} else if (bindingInfo.type == BindingType::Sampler) {
						auto& binding = bindings.emplace_back();
						binding.binding = bindingInfo.internalIndex;
						binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
						binding.descriptorCount = 1;
						binding.stageFlags = functionTypeToVkShaderStageFlags(function->functionInfo().functionType);
					}
				}

				// the members of the argument buffers, each a binding of its own
				const auto stageFlags = functionTypeToVkShaderStageFlags(function->functionInfo().functionType);
				for (const auto& argumentBuffer: function->functionInfo().argumentBuffers) {
					for (const auto& member: argumentBuffer.members) {
						if (member.kind == ArgumentBufferMemberKind::Pointer) {
							needUBO = true;
							continue;
						}
						auto& binding = bindings.emplace_back();
						binding.binding = member.internalIndex;
						binding.descriptorType = member.kind == ArgumentBufferMemberKind::Sampler ? VK_DESCRIPTOR_TYPE_SAMPLER : textureDescriptorType(bindingOfMember(member));
						binding.descriptorCount = 1;
						binding.stageFlags = stageFlags;
					}
				}

				if (needUBO) {
					// we need a UBO to store the buffer addresses
					auto& binding = bindings.emplace_back();
					binding.binding = 0;
					binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
					binding.descriptorCount = 1;
					binding.stageFlags = functionTypeToVkShaderStageFlags(function->functionInfo().functionType);
				}
			}

			VkDescriptorSetLayoutCreateInfo layoutInfo {};
			layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			layoutInfo.bindingCount = bindings.size();
			layoutInfo.pBindings = bindings.data();

			VkDescriptorSetLayout layout;

			if (DynamicVK::vkCreateDescriptorSetLayout(privateDevice->device(), &layoutInfo, nullptr, &layout) != VK_SUCCESS) {
				// TODO
				abort();
			}

			layouts[layoutIndex] = layout;
		};
	};
};
