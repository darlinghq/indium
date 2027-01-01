#pragma once

#include <indium/descriptor-set-recycler.private.hpp>
#include <indium/library.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <array>
#include <set>
#include <stdexcept>
#include <vector>

namespace Indium {
	/**
	 * The descriptor set layouts of a pipeline whose functions' own sets have the layouts `own`, followed by the
	 * resource heap's set (Iridium::resourceHeapSet) when a function `usesHeap`; an empty layout fills each set in
	 * between. Throws when the device cannot have the heap.
	 */
	inline std::vector<VkDescriptorSetLayout> pipelineSetLayouts(PrivateDevice& device, const VkDescriptorSetLayout* own, size_t count, bool usesHeap,
		uint32_t heapSet = Iridium::resourceHeapSet) {
		std::vector<VkDescriptorSetLayout> layouts(own, own + count);
		if (!usesHeap) {
			return layouts;
		}
		if (heapSet >= device.properties().limits.maxBoundDescriptorSets) {
			throw std::invalid_argument("The argument-buffer resource heap exceeds maxBoundDescriptorSets");
		}
		auto& heap = device.resourceHeap();
		auto heapLayout = heap.layout();
		if (heapLayout == VK_NULL_HANDLE) {
			throw std::invalid_argument("The function reads textures or samplers from an argument buffer, which needs the resource heap, and " + heap.unavailableReason());
		}
		while (layouts.size() < heapSet) {
			layouts.push_back(heap.emptyLayout());
		}
		layouts.push_back(heapLayout);
		return layouts;
	}

	template<size_t count>
	struct DescriptorSetLayouts {
	private:
		INDIUM_PREVENT_COPY(DescriptorSetLayouts);

	public:
		std::array<VkDescriptorSetLayout, count> layouts;
		std::shared_ptr<PrivateDevice> privateDevice;
		/** The bindings of the layouts, in a form that is equal for layouts that are defined identically. */
		std::vector<uint32_t> description;

		/** The sets of these layouts that draws and dispatches are done with. */
		std::shared_ptr<DescriptorSetRecycler> recycler;

		DescriptorSetLayouts(std::shared_ptr<PrivateDevice> device):
			privateDevice(device),
			recycler(std::make_shared<DescriptorSetRecycler>(device))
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
			// Pipeline creation rejects an array when the device lacks the feature. Without an array every element a
			// translated function has is written unless it is unbound.
			std::set<uint32_t> partiallyBound;

			if (function) {
				bool needUBO = false;

				for (const auto bindingInfo: function->functionInfo().bindings) {
					if (bindingInfo.type == BindingType::Buffer) {
						needUBO = true;
					} else if (bindingInfo.type == BindingType::Texture) {
						auto& binding = bindings.emplace_back();
						binding.binding = bindingInfo.internalIndex;
						binding.descriptorType = textureDescriptorType(bindingInfo);
						binding.descriptorCount = bindingInfo.arraySize * bindingInfo.arrayLength;
						if ((bindingInfo.resourceArray || bindingInfo.arrayLength > 1) && !!(privateDevice->features() & PrivateDevice::Feature::PartiallyBoundDescriptors)) {
							partiallyBound.insert(binding.binding);
						}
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
						binding.descriptorCount = bindingInfo.arrayLength;
						binding.stageFlags = functionTypeToVkShaderStageFlags(function->functionInfo().functionType);
					}
				}

				// the members of the argument buffers, each a binding of its own
				const auto stageFlags = functionTypeToVkShaderStageFlags(function->functionInfo().functionType);
				for (const auto& argumentBuffer: function->functionInfo().argumentBuffers) {
					if (function->functionInfo().usesResourceHeap || !argumentBuffer.membersHaveBindings) {
						continue;
					}
					for (const auto& member: argumentBuffer.members) {
						if (member.kind == ArgumentBufferMemberKind::Pointer) {
							needUBO = true;
							continue;
						}
						if (member.kind == ArgumentBufferMemberKind::Data) {
							continue;
						}
						auto& binding = bindings.emplace_back();
						binding.binding = member.internalIndex;
						binding.descriptorType = member.kind == ArgumentBufferMemberKind::Sampler ? VK_DESCRIPTOR_TYPE_SAMPLER : textureDescriptorType(bindingOfMember(member));
						// an array is one binding of arrayLength descriptors, of which an app writes the ones it encoded
						binding.descriptorCount = member.arrayLength;
						binding.stageFlags = stageFlags;
						if (member.arrayLength > 1) {
							partiallyBound.insert(binding.binding);
						}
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

			description.push_back(static_cast<uint32_t>(layoutIndex));
			description.push_back(static_cast<uint32_t>(bindings.size()));
			for (const auto& binding: bindings) {
				description.insert(description.end(), { binding.binding, static_cast<uint32_t>(binding.descriptorType),
					binding.descriptorCount, binding.stageFlags, static_cast<uint32_t>(partiallyBound.count(binding.binding)) });
			}

			VkDescriptorSetLayoutCreateInfo layoutInfo {};
			layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			layoutInfo.bindingCount = bindings.size();
			layoutInfo.pBindings = bindings.data();

			std::vector<VkDescriptorBindingFlags> bindingFlags;
			VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo {};
			if (!partiallyBound.empty()) {
				for (const auto& binding: bindings) {
					bindingFlags.push_back(partiallyBound.count(binding.binding) ? VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT : 0);
				}
				flagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
				flagsInfo.bindingCount = bindingFlags.size();
				flagsInfo.pBindingFlags = bindingFlags.data();
				layoutInfo.pNext = &flagsInfo;
			}

			VkDescriptorSetLayout layout;

			if (DynamicVK::vkCreateDescriptorSetLayout(privateDevice->device(), &layoutInfo, nullptr, &layout) != VK_SUCCESS) {
				// TODO
				abort();
			}

			layouts[layoutIndex] = layout;
		};
	};
};
