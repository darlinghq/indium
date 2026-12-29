// Copyright (C) 2026 Lubos Dolezel
//
// Distributed under the terms in the LICENSE file at the root of this repository.

#include <indium/resource-heap.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/sampler.private.hpp>
#include <indium/texture.private.hpp>

#include <iridium/iridium.hpp>

#include <array>

namespace {
	// a freed element is reused only once this many others have been freed after it
	constexpr size_t quarantine = 1024;
};

uint32_t Indium::ResourceHeap::Elements::take() {
	if (next < count) {
		return next++;
	}
	if (freed.size() - freedStart > quarantine) {
		auto element = freed[freedStart++];
		if (freedStart > freed.size() / 2) {
			freed.erase(freed.begin(), freed.begin() + freedStart);
			freedStart = 0;
		}
		return element;
	}
	return 0;
};

void Indium::ResourceHeap::Elements::give(uint32_t element) {
	if (element != 0 && element < count) {
		freed.push_back(element);
	}
};

Indium::ResourceHeap::ResourceHeap(PrivateDevice& device):
	_device(device)
{
	_textures.count = Iridium::resourceHeapTextureCount;
	_samplers.count = Iridium::resourceHeapSamplerCount;
};

Indium::ResourceHeap::~ResourceHeap() {
	if (_pool) {
		DynamicVK::vkDestroyDescriptorPool(_device.device(), _pool, nullptr);
	}
	if (_layout) {
		DynamicVK::vkDestroyDescriptorSetLayout(_device.device(), _layout, nullptr);
	}
	if (_emptyLayout) {
		DynamicVK::vkDestroyDescriptorSetLayout(_device.device(), _emptyLayout, nullptr);
	}
};

bool Indium::ResourceHeap::create() {
	if (_created) {
		return _set != VK_NULL_HANDLE;
	}
	_created = true;

	VkPhysicalDeviceDescriptorIndexingProperties indexing {};
	indexing.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;
	VkPhysicalDeviceProperties2 properties {};
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &indexing;
	DynamicVK::vkGetPhysicalDeviceProperties2(_device.physicalDevice(), &properties);

	VkPhysicalDeviceVulkan12Features features12 {};
	features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	VkPhysicalDeviceFeatures2 features {};
	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features.pNext = &features12;
	DynamicVK::vkGetPhysicalDeviceFeatures2(_device.physicalDevice(), &features);

	// the device enables every feature it has (see PrivateDevice::createLogicalDevice)
	const struct { bool has; const char* name; } required[] = {
		{ _device.nullDescriptorEnabled(), "nullDescriptor" },
		{ features12.descriptorBindingPartiallyBound != VK_FALSE, "descriptorBindingPartiallyBound" },
		{ features12.descriptorBindingSampledImageUpdateAfterBind != VK_FALSE, "descriptorBindingSampledImageUpdateAfterBind" },
		{ features12.descriptorBindingStorageImageUpdateAfterBind != VK_FALSE, "descriptorBindingStorageImageUpdateAfterBind" },
		{ features12.descriptorBindingUpdateUnusedWhilePending != VK_FALSE, "descriptorBindingUpdateUnusedWhilePending" },
		{ features12.shaderSampledImageArrayNonUniformIndexing != VK_FALSE, "shaderSampledImageArrayNonUniformIndexing" },
		{ features12.shaderStorageImageArrayNonUniformIndexing != VK_FALSE, "shaderStorageImageArrayNonUniformIndexing" },
	};
	for (const auto& feature: required) {
		if (!feature.has) {
			_unavailableReason = std::string("the device does not have the feature ") + feature.name;
			return false;
		}
	}
	const uint32_t textures = _textures.count;
	const uint32_t samplers = _samplers.count;
	const struct { uint64_t have; uint64_t need; const char* name; } limits[] = {
		{ properties.properties.limits.maxBoundDescriptorSets, Iridium::resourceHeapSet + 1, "maxBoundDescriptorSets" },
		{ indexing.maxDescriptorSetUpdateAfterBindSampledImages, 2ull * textures, "maxDescriptorSetUpdateAfterBindSampledImages" },
		{ indexing.maxDescriptorSetUpdateAfterBindStorageImages, textures, "maxDescriptorSetUpdateAfterBindStorageImages" },
		{ indexing.maxDescriptorSetUpdateAfterBindSamplers, 2ull * samplers, "maxDescriptorSetUpdateAfterBindSamplers" },
		{ indexing.maxPerStageDescriptorUpdateAfterBindSampledImages, 2ull * textures, "maxPerStageDescriptorUpdateAfterBindSampledImages" },
		{ indexing.maxPerStageDescriptorUpdateAfterBindStorageImages, textures, "maxPerStageDescriptorUpdateAfterBindStorageImages" },
		{ indexing.maxPerStageDescriptorUpdateAfterBindSamplers, 2ull * samplers, "maxPerStageDescriptorUpdateAfterBindSamplers" },
		{ indexing.maxPerStageUpdateAfterBindResources, 3ull * textures + 2ull * samplers, "maxPerStageUpdateAfterBindResources" },
	};
	for (const auto& limit: limits) {
		if (limit.have < limit.need) {
			_unavailableReason = std::string("the device's ") + limit.name + " is " + std::to_string(limit.have) + ", less than the " + std::to_string(limit.need) + " it needs";
			return false;
		}
	}

	using Binding = Iridium::ResourceHeapBinding;
	const std::array<std::pair<Binding, VkDescriptorType>, 5> kinds {{
		{ Binding::SampledImages, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
		{ Binding::StorageImages, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
		{ Binding::Samplers, VK_DESCRIPTOR_TYPE_SAMPLER },
		{ Binding::FetchImages, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
		{ Binding::ComparisonSamplers, VK_DESCRIPTOR_TYPE_SAMPLER },
	}};
	std::array<VkDescriptorSetLayoutBinding, 5> bindings {};
	std::array<VkDescriptorBindingFlags, 5> bindingFlags {};
	for (size_t i = 0; i < kinds.size(); ++i) {
		auto& binding = bindings[i];
		binding.binding = static_cast<uint32_t>(kinds[i].first);
		binding.descriptorType = kinds[i].second;
		binding.descriptorCount = kinds[i].second == VK_DESCRIPTOR_TYPE_SAMPLER ? samplers : textures;
		binding.stageFlags = VK_SHADER_STAGE_ALL;
		bindingFlags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
	}
	VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo {};
	flagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
	flagsInfo.bindingCount = bindingFlags.size();
	flagsInfo.pBindingFlags = bindingFlags.data();
	VkDescriptorSetLayoutCreateInfo layoutInfo {};
	layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layoutInfo.pNext = &flagsInfo;
	layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
	layoutInfo.bindingCount = bindings.size();
	layoutInfo.pBindings = bindings.data();
	if (DynamicVK::vkCreateDescriptorSetLayout(_device.device(), &layoutInfo, nullptr, &_layout) != VK_SUCCESS) {
		_layout = VK_NULL_HANDLE;
		_unavailableReason = "the resource heap's descriptor set layout could not be created";
		return false;
	}

	VkDescriptorSetLayoutCreateInfo emptyInfo {};
	emptyInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	if (DynamicVK::vkCreateDescriptorSetLayout(_device.device(), &emptyInfo, nullptr, &_emptyLayout) != VK_SUCCESS) {
		_emptyLayout = VK_NULL_HANDLE;
		_unavailableReason = "an empty descriptor set layout could not be created";
		return false;
	}

	const std::array<VkDescriptorPoolSize, 3> sizes {{
		{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * textures },
		{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, textures },
		{ VK_DESCRIPTOR_TYPE_SAMPLER, 2 * samplers },
	}};
	VkDescriptorPoolCreateInfo poolInfo {};
	poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
	poolInfo.maxSets = 1;
	poolInfo.poolSizeCount = sizes.size();
	poolInfo.pPoolSizes = sizes.data();
	if (DynamicVK::vkCreateDescriptorPool(_device.device(), &poolInfo, nullptr, &_pool) != VK_SUCCESS) {
		_pool = VK_NULL_HANDLE;
		_unavailableReason = "the resource heap's descriptor pool could not be created";
		return false;
	}

	VkDescriptorSetAllocateInfo allocateInfo {};
	allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocateInfo.descriptorPool = _pool;
	allocateInfo.descriptorSetCount = 1;
	allocateInfo.pSetLayouts = &_layout;
	if (DynamicVK::vkAllocateDescriptorSets(_device.device(), &allocateInfo, &_set) != VK_SUCCESS) {
		_set = VK_NULL_HANDLE;
		_unavailableReason = "the resource heap's descriptor set could not be allocated";
		return false;
	}
	return true;
};

VkDescriptorSetLayout Indium::ResourceHeap::layout() {
	std::lock_guard lock(_mutex);
	return create() ? _layout : VK_NULL_HANDLE;
};

VkDescriptorSetLayout Indium::ResourceHeap::emptyLayout() {
	std::lock_guard lock(_mutex);
	return create() ? _emptyLayout : VK_NULL_HANDLE;
};

VkDescriptorSet Indium::ResourceHeap::set() {
	std::lock_guard lock(_mutex);
	return create() ? _set : VK_NULL_HANDLE;
};

uint32_t Indium::ResourceHeap::addTexture(PrivateTexture& texture) {
	// a texture_buffer is a texel buffer, which the heap has no element kind for
	if (texture.bufferView() != VK_NULL_HANDLE) {
		return 0;
	}
	std::lock_guard lock(_mutex);
	if (!create()) {
		return 0;
	}
	auto element = _textures.take();
	if (element == 0) {
		return 0;
	}

	// the views the texture is accessed through, as for a binding (see createDescriptorSets): a texture that may be
	// written has a storage view, any other is read through its sampled and fetch views
	using Binding = Iridium::ResourceHeapBinding;
	std::vector<std::pair<Binding, VkImageView>> views;
	views.emplace_back(Binding::SampledImages, texture.sampledImageView());
	views.emplace_back(Binding::FetchImages, texture.fetchImageView());
	if (!!(texture.usage() & TextureUsage::ShaderWrite)) {
		views.emplace_back(Binding::StorageImages, texture.storageImageView());
	}
	std::vector<VkDescriptorImageInfo> infos(views.size());
	std::vector<VkWriteDescriptorSet> writes;
	for (size_t i = 0; i < views.size(); ++i) {
		if (views[i].second == VK_NULL_HANDLE) {
			continue;
		}
		infos[i].imageView = views[i].second;
		infos[i].imageLayout = texture.imageLayout();
		auto& write = writes.emplace_back();
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstSet = _set;
		write.dstBinding = static_cast<uint32_t>(views[i].first);
		write.dstArrayElement = element;
		write.descriptorCount = 1;
		write.descriptorType = views[i].first == Binding::StorageImages ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		write.pImageInfo = &infos[i];
	}
	DynamicVK::vkUpdateDescriptorSets(_device.device(), writes.size(), writes.data(), 0, nullptr);
	return element;
};

uint32_t Indium::ResourceHeap::addSampler(PrivateSamplerState& sampler) {
	std::lock_guard lock(_mutex);
	if (!create()) {
		return 0;
	}
	auto element = _samplers.take();
	if (element == 0) {
		return 0;
	}
	std::array<VkDescriptorImageInfo, 2> infos {};
	infos[0].sampler = sampler.sampler();
	infos[1].sampler = sampler.comparisonSampler();
	std::array<VkWriteDescriptorSet, 2> writes {};
	for (size_t i = 0; i < writes.size(); ++i) {
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = _set;
		writes[i].dstBinding = static_cast<uint32_t>(i == 0 ? Iridium::ResourceHeapBinding::Samplers : Iridium::ResourceHeapBinding::ComparisonSamplers);
		writes[i].dstArrayElement = element;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
		writes[i].pImageInfo = &infos[i];
	}
	DynamicVK::vkUpdateDescriptorSets(_device.device(), writes.size(), writes.data(), 0, nullptr);
	return element;
};

void Indium::ResourceHeap::removeTexture(uint32_t element) {
	std::lock_guard lock(_mutex);
	using Binding = Iridium::ResourceHeapBinding;
	std::array<VkDescriptorImageInfo, 3> infos {};
	std::array<VkWriteDescriptorSet, 3> writes {};
	const std::array<Binding, 3> bindings { Binding::SampledImages, Binding::StorageImages, Binding::FetchImages };
	for (size_t i = 0; i < writes.size(); ++i) {
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = _set;
		writes[i].dstBinding = static_cast<uint32_t>(bindings[i]);
		writes[i].dstArrayElement = element;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = bindings[i] == Binding::StorageImages
			? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		writes[i].pImageInfo = &infos[i];
	}
	DynamicVK::vkUpdateDescriptorSets(_device.device(), writes.size(), writes.data(), 0, nullptr);
	_textures.give(element);
};

void Indium::ResourceHeap::removeSampler(uint32_t element) {
	std::lock_guard lock(_mutex);
	using Binding = Iridium::ResourceHeapBinding;
	std::array<VkDescriptorImageInfo, 2> infos {};
	std::array<VkWriteDescriptorSet, 2> writes {};
	const std::array<Binding, 2> bindings { Binding::Samplers, Binding::ComparisonSamplers };
	for (size_t i = 0; i < writes.size(); ++i) {
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = _set;
		writes[i].dstBinding = static_cast<uint32_t>(bindings[i]);
		writes[i].dstArrayElement = element;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
		writes[i].pImageInfo = &infos[i];
	}
	DynamicVK::vkUpdateDescriptorSets(_device.device(), writes.size(), writes.data(), 0, nullptr);
	_samplers.give(element);
};
