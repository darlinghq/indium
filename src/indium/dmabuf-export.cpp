#include <indium/dmabuf-export.private.hpp>

#include <indium/dynamic-vk.hpp>

#include <algorithm>
#include <mutex>
#include <unistd.h>

// drm_fourcc.h: fourcc_code(a, b, c, d)
static constexpr uint32_t drmFourcc(char a, char b, char c, char d) {
	return static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) | (static_cast<uint32_t>(c) << 16) | (static_cast<uint32_t>(d) << 24);
}

static constexpr uint32_t drmFormatARGB8888 = drmFourcc('A', 'R', '2', '4');
static constexpr uint32_t drmFormatABGR8888 = drmFourcc('A', 'B', '2', '4');
static constexpr uint32_t drmFormatABGR16161616F = drmFourcc('A', 'B', '4', 'H');

static std::string describe(VkResult result) {
	switch (result) {
		case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
		case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
		case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
		case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
		case VK_ERROR_INVALID_EXTERNAL_HANDLE: return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
		case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
		default: return "VkResult " + std::to_string(static_cast<int>(result));
	}
}

// The semaphore side of the support check never needs the logical device.
bool Indium::PrivateDevice::supportsDMABufExport() const {
	const auto needed = Feature::ExternalMemoryFD | Feature::ExternalMemoryDMABuf | Feature::ImageDRMFormatModifier | Feature::ExternalSemaphoreFD;
	if ((_features & needed) != needed) {
		return false;
	}

	VkPhysicalDeviceExternalSemaphoreInfo info {};
	info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
	info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
	VkExternalSemaphoreProperties properties {};
	properties.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
	if (!DynamicVK::vkGetPhysicalDeviceExternalSemaphoreProperties.isAvailable()) {
		return false;
	}
	DynamicVK::vkGetPhysicalDeviceExternalSemaphoreProperties(physicalDevice(), &info, &properties);
	const auto both = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
	return (properties.externalSemaphoreFeatures & both) == both;
}

bool Indium::PrivateDevice::exportSemaphoreSyncFd(VkSemaphore semaphore, int& fd) {
	VkSemaphoreGetFdInfoKHR info {};
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR;
	info.semaphore = semaphore;
	info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
	fd = -1;
	return DynamicVK::vkGetSemaphoreFdKHR(device(), &info, &fd) == VK_SUCCESS;
}

bool Indium::PrivateDevice::importSemaphoreSyncFd(VkSemaphore semaphore, int fd) {
	VkImportSemaphoreFdInfoKHR info {};
	info.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR;
	info.semaphore = semaphore;
	info.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
	info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
	info.fd = fd;
	return DynamicVK::vkImportSemaphoreFdKHR(device(), &info) == VK_SUCCESS;
}

uint32_t Indium::DMABufImage::fourccForFormat(VkFormat format) {
	switch (format) {
		case VK_FORMAT_B8G8R8A8_SRGB:
		case VK_FORMAT_B8G8R8A8_UNORM: return drmFormatARGB8888;
		// the same bytes as UNORM: an importer reads the sRGB image's stored values
		case VK_FORMAT_R8G8B8A8_SRGB:
		case VK_FORMAT_R8G8B8A8_UNORM: return drmFormatABGR8888;
		case VK_FORMAT_R16G16B16A16_SFLOAT: return drmFormatABGR16161616F;
		default: return 0;
	}
}

// What the image has to be able to do with a modifier, for its usage.
static VkFormatFeatureFlags featuresForUsage(VkImageUsageFlags usage) {
	VkFormatFeatureFlags features = 0;
	if (usage & VK_IMAGE_USAGE_SAMPLED_BIT) features |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if (usage & VK_IMAGE_USAGE_STORAGE_BIT) features |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) features |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
	if (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) features |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
	if (usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) features |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	return features;
}

static VkExternalMemoryFeatureFlags imageDMABufFeatures(const std::shared_ptr<Indium::PrivateDevice>& device,
	VkFormat format, VkImageUsageFlags usage, uint32_t width, uint32_t height, uint64_t modifier)
{
	VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifierQuery {};
	modifierQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT;
	modifierQuery.drmFormatModifier = modifier;
	modifierQuery.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	VkPhysicalDeviceExternalImageFormatInfo externalQuery {};
	externalQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
	externalQuery.pNext = &modifierQuery;
	externalQuery.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

	VkPhysicalDeviceImageFormatInfo2 query {};
	query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
	query.pNext = &externalQuery;
	query.format = format;
	query.type = VK_IMAGE_TYPE_2D;
	query.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
	query.usage = usage;

	VkExternalImageFormatProperties externalProperties {};
	externalProperties.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
	VkImageFormatProperties2 imageProperties {};
	imageProperties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
	imageProperties.pNext = &externalProperties;

	if (Indium::DynamicVK::vkGetPhysicalDeviceImageFormatProperties2(device->physicalDevice(), &query, &imageProperties) != VK_SUCCESS ||
		imageProperties.imageFormatProperties.maxExtent.width < width ||
		imageProperties.imageFormatProperties.maxExtent.height < height) {
		return 0;
	}
	return externalProperties.externalMemoryProperties.externalMemoryFeatures;
}

std::vector<uint64_t> Indium::DMABufImage::exportableModifiers(const std::shared_ptr<PrivateDevice>& device, VkFormat format, VkImageUsageFlags usage, uint32_t width, uint32_t height) {
	std::vector<uint64_t> result;
	if (!device->supportsDMABufExport() || !DynamicVK::vkGetPhysicalDeviceFormatProperties2.isAvailable() || !DynamicVK::vkGetPhysicalDeviceImageFormatProperties2.isAvailable()) {
		return result;
	}

	VkDrmFormatModifierPropertiesListEXT list {};
	list.sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT;
	VkFormatProperties2 properties {};
	properties.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
	properties.pNext = &list;
	DynamicVK::vkGetPhysicalDeviceFormatProperties2(device->physicalDevice(), format, &properties);
	if (list.drmFormatModifierCount == 0) {
		return result;
	}
	std::vector<VkDrmFormatModifierPropertiesEXT> modifiers(list.drmFormatModifierCount);
	list.pDrmFormatModifierProperties = modifiers.data();
	DynamicVK::vkGetPhysicalDeviceFormatProperties2(device->physicalDevice(), format, &properties);
	modifiers.resize(list.drmFormatModifierCount);

	const auto features = featuresForUsage(usage);
	for (const auto& modifier: modifiers) {
		if (modifier.drmFormatModifierPlaneCount != 1 || (modifier.drmFormatModifierTilingFeatures & features) != features) {
			continue;
		}

		if (!(imageDMABufFeatures(device, format, usage, width, height, modifier.drmFormatModifier) &
			VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) {
			continue;
		}
		result.push_back(modifier.drmFormatModifier);
	}
	return result;
}

std::unique_ptr<Indium::DMABufImage> Indium::DMABufImage::create(const std::shared_ptr<PrivateDevice>& device,
	const Descriptor& descriptor, std::string* failure)
{
	return createAllocation(device, descriptor, false, failure);
}

std::unique_ptr<Indium::DMABufImage> Indium::DMABufImage::createForLinearVulkanPeer(const std::shared_ptr<PrivateDevice>& device,
	const Descriptor& descriptor, std::string* failure)
{
	return createAllocation(device, descriptor, true, failure);
}

std::unique_ptr<Indium::DMABufImage> Indium::DMABufImage::createAllocation(const std::shared_ptr<PrivateDevice>& device,
	const Descriptor& descriptor, bool vulkanPeerLinear, std::string* failure)
{
	const auto fail = [&](std::string why) -> std::unique_ptr<DMABufImage> {
		if (failure) {
			*failure = std::move(why);
		}
		return nullptr;
	};

	if (!device->supportsDMABufExport()) {
		return fail("the device cannot export DMA-BUFs with sync files (needs VK_EXT_external_memory_dma_buf, VK_EXT_image_drm_format_modifier and VK_KHR_external_semaphore_fd)");
	}
	const uint32_t fourcc = fourccForFormat(descriptor.format);
	if (fourcc == 0) {
		return fail("the format has no DRM fourcc");
	}
	if (descriptor.width == 0 || descriptor.height == 0 || descriptor.usage == 0) {
		return fail("the image has no size or no usage");
	}
	if (descriptor.modifiers.empty()) {
		return fail("the importer offered no DRM format modifiers");
	}

	std::vector<uint64_t> common;
	if (vulkanPeerLinear) {
		constexpr uint64_t linear = 0;
		constexpr auto both = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
		if (std::find(descriptor.modifiers.begin(), descriptor.modifiers.end(), linear) == descriptor.modifiers.end() ||
			!DynamicVK::vkGetPhysicalDeviceImageFormatProperties2.isAvailable() ||
			(imageDMABufFeatures(device, descriptor.format, descriptor.usage, descriptor.width, descriptor.height, linear) & both) != both) {
			return fail("the exact linear Vulkan image cannot be exported and imported");
		}
		common.push_back(linear);
	} else {
		const auto offered = exportableModifiers(device, descriptor.format, descriptor.usage, descriptor.width, descriptor.height);
		for (auto modifier: offered) {
			if (std::find(descriptor.modifiers.begin(), descriptor.modifiers.end(), modifier) != descriptor.modifiers.end()) {
				common.push_back(modifier);
			}
		}
		if (common.empty()) {
			return fail("no DRM format modifier is both exportable by Vulkan (" + std::to_string(offered.size()) + " offered) and importable (" + std::to_string(descriptor.modifiers.size()) + " offered)");
		}
	}

	std::unique_ptr<DMABufImage> self(new DMABufImage(device));
	const auto logical = device->device();

	VkImageDrmFormatModifierListCreateInfoEXT modifierList {};
	modifierList.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT;
	modifierList.drmFormatModifierCount = static_cast<uint32_t>(common.size());
	modifierList.pDrmFormatModifiers = common.data();

	VkExternalMemoryImageCreateInfo externalInfo {};
	externalInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	externalInfo.pNext = &modifierList;
	externalInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

	VkImageCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.pNext = &externalInfo;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = descriptor.format;
	info.extent = { descriptor.width, descriptor.height, 1 };
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
	info.usage = descriptor.usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	auto status = DynamicVK::vkCreateImage(logical, &info, nullptr, &self->_image);
	if (status != VK_SUCCESS) {
		self->_image = VK_NULL_HANDLE;
		return fail("vkCreateImage: " + describe(status));
	}

	VkMemoryRequirements requirements {};
	DynamicVK::vkGetImageMemoryRequirements(logical, self->_image, &requirements);

	auto memoryType = device->memoryTypeIndex(requirements.memoryTypeBits, StorageMode::Private);
	if (!memoryType) {
		return fail("no device memory type fits the image");
	}

	VkMemoryDedicatedAllocateInfo dedicatedInfo {};
	dedicatedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicatedInfo.image = self->_image;

	VkExportMemoryAllocateInfo exportInfo {};
	exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	exportInfo.pNext = &dedicatedInfo;
	exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

	VkMemoryAllocateInfo allocateInfo {};
	allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocateInfo.pNext = &exportInfo;
	allocateInfo.allocationSize = requirements.size;
	allocateInfo.memoryTypeIndex = *memoryType;

	status = DynamicVK::vkAllocateMemory(logical, &allocateInfo, nullptr, &self->_memory);
	if (status != VK_SUCCESS) {
		self->_memory = VK_NULL_HANDLE;
		return fail("vkAllocateMemory of " + std::to_string(requirements.size) + " bytes: " + describe(status));
	}

	status = DynamicVK::vkBindImageMemory(logical, self->_image, self->_memory, 0);
	if (status != VK_SUCCESS) {
		return fail("vkBindImageMemory: " + describe(status));
	}

	VkImageDrmFormatModifierPropertiesEXT chosen {};
	chosen.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT;
	status = DynamicVK::vkGetImageDrmFormatModifierPropertiesEXT(logical, self->_image, &chosen);
	if (status != VK_SUCCESS) {
		return fail("vkGetImageDrmFormatModifierPropertiesEXT: " + describe(status));
	}

	VkImageSubresource subresource {};
	subresource.aspectMask = VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT;
	VkSubresourceLayout layout {};
	DynamicVK::vkGetImageSubresourceLayout(logical, self->_image, &subresource, &layout);

	VkMemoryGetFdInfoKHR fdInfo {};
	fdInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	fdInfo.memory = self->_memory;
	fdInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
	int fd = -1;
	status = DynamicVK::vkGetMemoryFdKHR(logical, &fdInfo, &fd);
	if (status != VK_SUCCESS || fd < 0) {
		return fail("vkGetMemoryFdKHR: " + describe(status));
	}

	self->_export.fd = fd;
	self->_export.fourcc = fourcc;
	self->_export.modifier = chosen.drmFormatModifier;
	self->_export.offset = static_cast<uint32_t>(layout.offset);
	self->_export.pitch = static_cast<uint32_t>(layout.rowPitch);
	self->_export.size = requirements.size;
	self->_export.format = descriptor.format;
	self->_export.width = descriptor.width;
	self->_export.height = descriptor.height;
	return self;
}

Indium::DMABufImage::~DMABufImage() {
	if (_export.fd >= 0) {
		close(_export.fd);
	}
	// A failed create() also gets here, with whatever it made so far; null handles are ignored.
	if (_image != VK_NULL_HANDLE) {
		DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
	}
	if (_memory != VK_NULL_HANDLE) {
		DynamicVK::vkFreeMemory(_device->device(), _memory, nullptr);
	}
}
