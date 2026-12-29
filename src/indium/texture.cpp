#include <indium/texture.private.hpp>
#include <indium/device.private.hpp>
#include <indium/types.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/view-formats.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/dmabuf-export.private.hpp>
#include <indium/multisample-readback-kernel.private.hpp>

#include <stdexcept>
#include <cstring>
#include <numeric>
#include <algorithm>
#include <functional>
#include <optional>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

// Submits a one-time command buffer to the graphics queue and waits until it is done. Returns false if the device is lost,
// on which nothing runs any more; any other failure has no way to be reported. The caller holds the mutex of the
// command buffer's pool.
static bool submitAndWait(Indium::PrivateDevice& device, VkCommandBuffer commandBuffer) {
	VkFenceCreateInfo fenceInfo {};
	fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	VkFence fence = VK_NULL_HANDLE;
	if (Indium::DynamicVK::vkCreateFence(device.device(), &fenceInfo, nullptr, &fence) != VK_SUCCESS) {
		// TODO
		abort();
	}

	VkSubmitInfo submitInfo {};
	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &commandBuffer;
	const char* call = "vkQueueSubmit";
	VkResult result;
	{
		std::lock_guard queueLock(device.graphicsQueueMutex());
		result = Indium::DynamicVK::vkQueueSubmit(device.graphicsQueue(), 1, &submitInfo, fence);
	}
	if (result == VK_SUCCESS) {
		call = "vkWaitForFences";
		result = Indium::DynamicVK::vkWaitForFences(device.device(), 1, &fence, VK_TRUE, UINT64_MAX);
	}
	if (result != VK_SUCCESS) {
		device.noteVulkanFailure(result, call);
		if (!device.deviceLost()) {
			abort();
		}
	}
	Indium::DynamicVK::vkDestroyFence(device.device(), fence, nullptr);
	return result == VK_SUCCESS;
}

Indium::Texture::~Texture() {};
Indium::PrivateTexture::~PrivateTexture() {
	for (auto view: _storageLevelViews) {
		if (view != VK_NULL_HANDLE) {
			DynamicVK::vkDestroyImageView(_device->device(), view, nullptr);
		}
	}
	if (_pixelSampledView != VK_NULL_HANDLE) {
		DynamicVK::vkDestroyImageView(_device->device(), _pixelSampledView, nullptr);
	}
};

VkImageView Indium::PrivateTexture::pixelSampledImageView() {
	auto type = textureType();
	bool oneDimensional = type == TextureType::e1D;
	if ((!oneDimensional && type != TextureType::e2D && type != TextureType::e2DArray && type != TextureType::e1DArray) || (mipmapLevelCount() <= 1 && arrayLength() <= 1)) {
		return sampledImageView();
	}
	std::lock_guard lock(_storageLevelMutex);
	if (_pixelSampledView == VK_NULL_HANDLE) {
		VkImageViewCreateInfo info {};
		info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		info.image = image();
		info.viewType = (oneDimensional || type == TextureType::e1DArray) ? VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;
		// as the sampled view: a format stored in another Vulkan format (A8 as R8) is read through the swizzle that gives
		// the Metal format's channels
		bool implicitSwizzle = _device->needsImplicitSwizzle(pixelFormat());
		info.format = implicitSwizzle ? imageFormat() : _device->textureVkFormat(pixelFormat());
		auto swizzle = implicitSwizzle ? composeTextureSwizzle(pixelFormatImplicitSwizzle(pixelFormat()), this->swizzle()) : this->swizzle();
		info.components.r = textureSwizzleToVkComponentSwizzle(swizzle.red);
		info.components.g = textureSwizzleToVkComponentSwizzle(swizzle.green);
		info.components.b = textureSwizzleToVkComponentSwizzle(swizzle.blue);
		info.components.a = textureSwizzleToVkComponentSwizzle(swizzle.alpha);
		// a sampler reads the depth of a combined depth/stencil texture
		auto aspect = pixelFormatToVkImageAspectFlags(pixelFormat());
		info.subresourceRange.aspectMask = (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : aspect;
		info.subresourceRange.baseMipLevel = imageBaseLevel();
		info.subresourceRange.levelCount = 1;
		info.subresourceRange.baseArrayLayer = imageBaseLayer();
		info.subresourceRange.layerCount = 1;
		VkImageViewUsageCreateInfo viewUsage {};
		if (auto usage = viewUsageWithoutStorage(); usage != 0 && info.format != imageFormat()) {
			viewUsage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
			viewUsage.usage = usage;
			info.pNext = &viewUsage;
		}
		if (DynamicVK::vkCreateImageView(_device->device(), &info, nullptr, &_pixelSampledView) != VK_SUCCESS) {
			_pixelSampledView = VK_NULL_HANDLE;
			return sampledImageView();
		}
	}
	return _pixelSampledView;
};

VkFormat Indium::PrivateTexture::storageImageFormat() {
	return _device->textureVkFormat(pixelFormat());
};

VkFormatFeatureFlags2 Indium::PrivateTexture::storageImageFormatFeatures() {
	auto root = this;
	while (auto view = dynamic_cast<TextureView*>(root)) root = view->original().get();
	auto texture = dynamic_cast<ConcreteTexture*>(root);
	auto tiling = texture ? texture->imageTiling() : VK_IMAGE_TILING_OPTIMAL;
	auto format = storageImageFormat();
	auto device = _device->physicalDevice();

	VkFormatProperties3 properties3 {};
	properties3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
	VkFormatProperties2 properties {};
	properties.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
	properties.pNext = &properties3;
	DynamicVK::vkGetPhysicalDeviceFormatProperties2(device, format, &properties);

	auto features = tiling == VK_IMAGE_TILING_LINEAR ? properties3.linearTilingFeatures : properties3.optimalTilingFeatures;
	if (tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
		VkImageDrmFormatModifierPropertiesEXT modifier {};
		modifier.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT;
		if (DynamicVK::vkGetImageDrmFormatModifierPropertiesEXT(_device->device(), image(), &modifier) != VK_SUCCESS) {
			throw std::invalid_argument("Imageblock texture requires DRM modifier storage format features");
		}
		VkDrmFormatModifierPropertiesList2EXT list {};
		list.sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_2_EXT;
		properties.pNext = &list;
		DynamicVK::vkGetPhysicalDeviceFormatProperties2(device, format, &properties);
		std::vector<VkDrmFormatModifierProperties2EXT> formats(list.drmFormatModifierCount);
		list.pDrmFormatModifierProperties = formats.data();
		DynamicVK::vkGetPhysicalDeviceFormatProperties2(device, format, &properties);
		auto found = std::find_if(formats.begin(), formats.begin() + list.drmFormatModifierCount, [&](const auto& entry) {
			return entry.drmFormatModifier == modifier.drmFormatModifier;
		});
		features = found == formats.begin() + list.drmFormatModifierCount ? 0 : found->drmFormatModifierTilingFeatures;
	}
	return features;
}

void Indium::PrivateTexture::requireFormatlessStorageAccess(VkFormatFeatureFlags2 required) {
	if (!(imageUsage() & VK_IMAGE_USAGE_STORAGE_BIT)) {
		throw std::invalid_argument("Explicit imageblock texture requires VK_IMAGE_USAGE_STORAGE_BIT");
	}
	// Vulkan checks the formatless features of the actual view at dispatch.
	auto missing = required & ~storageImageFormatFeatures();
	if (missing & VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT) {
		throw std::invalid_argument("Explicit imageblock texture requires VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT");
	}
	if (missing & VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT) {
		throw std::invalid_argument("Explicit imageblock texture requires VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT");
	}
}

VkImageView Indium::PrivateTexture::storageLevelImageView(size_t level) {
	std::lock_guard lock(_storageLevelMutex);
	auto levels = std::max<size_t>(mipmapLevelCount(), 1);
	level = std::min(level, levels - 1);
	if (_storageLevelViews.size() < levels) {
		_storageLevelViews.resize(levels, VK_NULL_HANDLE);
	}
	if (_storageLevelViews[level] == VK_NULL_HANDLE) {
		VkImageViewCreateInfo info {};
		info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		info.image = image();
		info.viewType = textureTypeToVkImageViewType(textureType());
		info.format = storageImageFormat();
		// a storage image is not swizzled
		info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		info.subresourceRange.baseMipLevel = imageBaseLevel() + level;
		info.subresourceRange.levelCount = 1;
		info.subresourceRange.baseArrayLayer = imageBaseLayer();
		info.subresourceRange.layerCount = vulkanArrayLength();
		if (DynamicVK::vkCreateImageView(_device->device(), &info, nullptr, &_storageLevelViews[level]) != VK_SUCCESS) {
			return imageView();
		}
	}
	return _storageLevelViews[level];
};

std::shared_ptr<Indium::Texture> Indium::Texture::parentTexture() const {
	return nullptr;
};

size_t Indium::Texture::parentRelativeLevel() const {
	return 0;
};

size_t Indium::Texture::parentRelativeSlice() const {
	return 0;
};

std::shared_ptr<Indium::Buffer> Indium::Texture::buffer() const {
	return nullptr;
};

size_t Indium::Texture::bufferOffset() const {
	return 0;
};

size_t Indium::Texture::bufferBytesPerRow() const {
	return 0;
};

std::shared_ptr<Indium::Texture> Indium::PrivateTexture::newTextureView(PixelFormat pixelFormat) {
	return newTextureView(
		pixelFormat,
		textureType(),
		// every level and slice of this texture: the ranges of a view are relative to what it is made from
		Range<size_t> { 0, mipmapLevelCount() },
		Range<size_t> { 0, vulkanArrayLength() }
	);
};

std::shared_ptr<Indium::Texture> Indium::PrivateTexture::newTextureView(PixelFormat pixelFormat, TextureType textureType, const Range<size_t>& levels, const Range<size_t>& layers) {
	return newTextureView(
		pixelFormat,
		textureType,
		levels,
		layers,
		swizzle()
	);
};

std::shared_ptr<Indium::Texture> Indium::PrivateTexture::newTextureView(PixelFormat pixelFormat, TextureType textureType, const Range<size_t>& levels, const Range<size_t>& layers, const TextureSwizzleChannels& swizzle) {
	// A view needs a pixel format that is compatible with the texture's (same texel size, or the stencil
	// of a combined depth/stencil texture) and that has a Vulkan equivalent. Anything else has no view.
	if (!pixelFormatsViewCompatible(this->pixelFormat(), pixelFormat)) {
		return nullptr;
	}
	if (!pixelFormatIsStencilView(pixelFormat) && pixelFormatToVkFormat(pixelFormat) == VK_FORMAT_UNDEFINED) {
		return nullptr;
	}
	// Reinterpreting the texels as another format needs an image created for it, which is what
	// MTLTextureUsagePixelFormatView asks for.
	if (pixelFormat != this->pixelFormat() && !pixelFormatIsStencilView(pixelFormat) && !imageIsMutableFormat()) {
		return nullptr;
	}
	return std::make_shared<Indium::TextureView>(
		shared_from_this(),
		pixelFormat,
		textureType,
		pixelFormatToVkImageAspectFlags(pixelFormat),
		swizzle,
		levels,
		layers
	);
};

size_t Indium::PrivateTexture::vulkanArrayLength() const {
	return arrayLength();
};

// The UNORM sibling has the same texel layout and can be used as a storage image.
VkFormat Indium::unormSiblingOfSrgb(VkFormat format) {
	switch (format) {
		case VK_FORMAT_R8_SRGB: return VK_FORMAT_R8_UNORM;
		case VK_FORMAT_R8G8_SRGB: return VK_FORMAT_R8G8_UNORM;
		case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
		case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
		default: return VK_FORMAT_UNDEFINED;
	}
}

namespace {
	// The view a shader samples through, when it has to differ from the view that is attached or stored to:
	// - a view that names both the depth and stencil aspects is fine as an attachment, but a descriptor may
	//   only name one aspect. Metal samples the depth of such a texture, so use a depth-only view.
	// - a format whose Vulkan format has other channels than the Metal one (A8Unorm stored as R8, on a device
	//   without VK_FORMAT_A8_UNORM_KHR) is read through a swizzle, which an attachment or storage view cannot have.
	// Returns VK_NULL_HANDLE when `info` needs no such view.
	VkImageView createSampledImageView(const Indium::PrivateDevice& privateDevice, VkImageViewCreateInfo info, Indium::PixelFormat pixelFormat, const Indium::TextureSwizzleChannels& userSwizzle) {
		VkDevice device = privateDevice.device();
		constexpr VkImageAspectFlags depthStencil = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		bool combined = (info.subresourceRange.aspectMask & depthStencil) == depthStencil;
		bool swizzled = privateDevice.needsImplicitSwizzle(pixelFormat);
		if (!combined && !swizzled) {
			return VK_NULL_HANDLE;
		}
		if (combined) {
			info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		}
		if (swizzled) {
			auto composed = Indium::composeTextureSwizzle(Indium::pixelFormatImplicitSwizzle(pixelFormat), userSwizzle);
			info.components.r = Indium::textureSwizzleToVkComponentSwizzle(composed.red);
			info.components.g = Indium::textureSwizzleToVkComponentSwizzle(composed.green);
			info.components.b = Indium::textureSwizzleToVkComponentSwizzle(composed.blue);
			info.components.a = Indium::textureSwizzleToVkComponentSwizzle(composed.alpha);
		}
		VkImageView view = VK_NULL_HANDLE;
		if (Indium::DynamicVK::vkCreateImageView(device, &info, nullptr, &view) != VK_SUCCESS) {
			throw std::runtime_error("Failed to create the sampled view of a texture");
		}
		return view;
	}

	// The faces of a cube or cube array view as a 2D array, sampled as `createSampledImageView` would, for a
	// shader that fetches from it (an image fetch takes no cube image). VK_NULL_HANDLE for any other view.
	VkImageView createFaceArrayView(const Indium::PrivateDevice& privateDevice, VkImageViewCreateInfo info, Indium::PixelFormat pixelFormat, const Indium::TextureSwizzleChannels& userSwizzle) {
		if (info.viewType != VK_IMAGE_VIEW_TYPE_CUBE && info.viewType != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
			return VK_NULL_HANDLE;
		}
		info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
		VkImageView view = createSampledImageView(privateDevice, info, pixelFormat, userSwizzle);
		if (view == VK_NULL_HANDLE && Indium::DynamicVK::vkCreateImageView(privateDevice.device(), &info, nullptr, &view) != VK_SUCCESS) {
			throw std::runtime_error("Failed to create the face array view of a cube texture");
		}
		return view;
	}
};

// A view starts at one of its texture's levels, and has the size of that level.
size_t Indium::TextureView::levelExtent(size_t extent) const {
	size_t last = _original->mipmapLevelCount() == 0 ? 0 : _original->mipmapLevelCount() - 1;
	return std::max<size_t>(1, extent >> std::min(_levels.start, last));
};

Indium::TextureView::TextureView(std::shared_ptr<PrivateTexture> original, PixelFormat pixelFormat, TextureType textureType, VkImageAspectFlags imageAspect, TextureSwizzleChannels swizzle, const Range<size_t>& levels, const Range<size_t>& layers):
	PrivateTexture(std::dynamic_pointer_cast<PrivateDevice>(original->device())),
	_original(original),
	_pixelFormat(pixelFormat),
	_textureType(textureType),
	_imageAspect(imageAspect),
	_levels(levels),
	_layers(layers),
	_swizzle(swizzle)
{
	// a view of a view starts where all of its ancestors start in the underlying image
	size_t parentLevelStart = 0;
	size_t parentLayerStart = 0;
	for (std::shared_ptr<Texture> parent = _original; parent; parent = parent->parentTexture()) {
		parentLevelStart += parent->parentRelativeLevel();
		parentLayerStart += parent->parentRelativeSlice();
	}

	auto parentLevelEnd = parentLevelStart + _original->mipmapLevelCount() - 1;
	auto levelStart = std::min(parentLevelStart + _levels.start, parentLevelEnd);
	auto levelEnd = std::min(levelStart + _levels.length - 1, parentLevelEnd);

	// the layers of a view are slices: the faces of a cube texture count one each
	auto parentLayerEnd = parentLayerStart + _original->vulkanArrayLength() - 1;
	auto layerStart = std::min(parentLayerStart + _layers.start, parentLayerEnd);
	auto layerEnd = std::min(layerStart + _layers.length - 1, parentLayerEnd);

	_rootLevel = levelStart;
	_rootLayer = layerStart;

	VkImageViewCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = _original->image();
	info.viewType = textureTypeToVkImageViewType(_textureType);
	auto privateDevice = std::dynamic_pointer_cast<PrivateDevice>(_original->device());
	info.format = pixelFormatIsStencilView(_pixelFormat) ? _original->imageFormat() : privateDevice->textureVkFormat(_pixelFormat);
	info.components.r = textureSwizzleToVkComponentSwizzle(_swizzle.red);
	info.components.g = textureSwizzleToVkComponentSwizzle(_swizzle.green);
	info.components.b = textureSwizzleToVkComponentSwizzle(_swizzle.blue);
	info.components.a = textureSwizzleToVkComponentSwizzle(_swizzle.alpha);
	if (info.format == VK_FORMAT_A8_UNORM_KHR && _original->imageFormat() != VK_FORMAT_A8_UNORM_KHR) {
		// VK_FORMAT_A8_UNORM_KHR is not in the format compatibility class of R8, so an image that was not made
		// as A8 is viewed in its own format and read through the swizzle that gives the alpha-only layout.
		info.format = _original->imageFormat();
		auto composed = Indium::composeTextureSwizzle(Indium::pixelFormatImplicitSwizzle(_pixelFormat), _swizzle);
		info.components.r = textureSwizzleToVkComponentSwizzle(composed.red);
		info.components.g = textureSwizzleToVkComponentSwizzle(composed.green);
		info.components.b = textureSwizzleToVkComponentSwizzle(composed.blue);
		info.components.a = textureSwizzleToVkComponentSwizzle(composed.alpha);
	}
	info.subresourceRange.aspectMask = _imageAspect;
	info.subresourceRange.baseMipLevel = levelStart;
	info.subresourceRange.levelCount = levelEnd - levelStart + 1;
	info.subresourceRange.baseArrayLayer = layerStart;
	info.subresourceRange.layerCount = layerEnd - layerStart + 1;

	// A view in an sRGB format of an image that shaders write cannot be used for storage. They write through a view in
	// the UNORM format with the same layout and encode the values, as they do for a texture of an sRGB format (see
	// the usage of ConcreteTexture's image).
	VkImageViewUsageCreateInfo viewUsage {};
	if (auto usage = _original->imageUsage(); (usage & VK_IMAGE_USAGE_STORAGE_BIT) && _original->imageIsMutableFormat() && unormSiblingOfSrgb(info.format) != VK_FORMAT_UNDEFINED) {
		_storageImageFormat = unormSiblingOfSrgb(info.format);
		viewUsage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
		viewUsage.usage = usage & ~VK_IMAGE_USAGE_STORAGE_BIT;
		info.pNext = &viewUsage;
	}

	if (DynamicVK::vkCreateImageView(privateDevice->device(), &info, nullptr, &_imageView) != VK_SUCCESS) {
		// TODO
		abort();
	}

	if (_storageImageFormat != VK_FORMAT_UNDEFINED) {
		VkImageViewCreateInfo storageInfo = info;
		storageInfo.pNext = nullptr;
		storageInfo.format = _storageImageFormat;
		storageInfo.components = {};
		if (DynamicVK::vkCreateImageView(privateDevice->device(), &storageInfo, nullptr, &_storageImageView) != VK_SUCCESS) {
			abort();
		}
	}

	_sampledImageView = createSampledImageView(*privateDevice, info, _pixelFormat, _swizzle);
	_faceArrayView = createFaceArrayView(*privateDevice, info, _pixelFormat, _swizzle);
};

Indium::TextureView::~TextureView() {
	auto device = std::dynamic_pointer_cast<PrivateDevice>(_original->device())->device();
	if (_storageImageView) {
		DynamicVK::vkDestroyImageView(device, _storageImageView, nullptr);
	}
	if (_faceArrayView) {
		DynamicVK::vkDestroyImageView(device, _faceArrayView, nullptr);
	}
	if (_sampledImageView) {
		DynamicVK::vkDestroyImageView(device, _sampledImageView, nullptr);
	}
	DynamicVK::vkDestroyImageView(device, _imageView, nullptr);
};

VkImageView Indium::TextureView::fetchImageView() {
	return _faceArrayView ? _faceArrayView : sampledImageView();
};

VkImageView Indium::TextureView::sampledImageView() {
	return _sampledImageView ? _sampledImageView : _imageView;
};

Indium::PixelFormat Indium::TextureView::pixelFormat() const {
	return _pixelFormat;
};

Indium::TextureType Indium::TextureView::textureType() const {
	return _textureType;
};

size_t Indium::TextureView::width() const {
	return levelExtent(_original->width());
};

size_t Indium::TextureView::height() const {
	return levelExtent(_original->height());
};

size_t Indium::TextureView::depth() const {
	return levelExtent(_original->depth());
};

size_t Indium::TextureView::mipmapLevelCount() const {
	return _levels.length;
};

size_t Indium::TextureView::arrayLength() const {
	return _layers.length;
};

size_t Indium::TextureView::sampleCount() const {
	return _original->sampleCount();
};

bool Indium::TextureView::framebufferOnly() const {
	return _original->framebufferOnly();
};

Indium::TextureUsage Indium::TextureView::usage() const {
	return _original->usage();
};

bool Indium::TextureView::allowGPUOptimizedContents() const {
	return _original->allowGPUOptimizedContents();
};

bool Indium::TextureView::shareable() const {
	return _original->shareable();
};

Indium::TextureSwizzleChannels Indium::TextureView::swizzle() const {
	return _swizzle;
};

std::shared_ptr<Indium::Texture> Indium::TextureView::parentTexture() const {
	return _original;
};

size_t Indium::TextureView::parentRelativeLevel() const {
	return _levels.start;
};

size_t Indium::TextureView::parentRelativeSlice() const {
	return _layers.start;
};

VkImageView Indium::TextureView::imageView() {
	return _imageView;
};

VkImage Indium::TextureView::image() {
	return _original->image();
};

std::shared_ptr<Indium::Device> Indium::TextureView::device() {
	return _original->device();
};

VkImageLayout Indium::TextureView::imageLayout() {
	return _original->imageLayout();
};

VkFormat Indium::TextureView::imageFormat() {
	return _original->imageFormat();
};

bool Indium::TextureView::imageIsMutableFormat() {
	return _original->imageIsMutableFormat();
};

bool Indium::TextureView::canBeInputAttachment() {
	return _original->canBeInputAttachment();
};

const Indium::TimelineSemaphore& Indium::TextureView::acquire(uint64_t& waitValue, std::shared_ptr<BinarySemaphore>& extraWaitSemaphore, uint64_t& signalValue) {
	return _original->acquire(waitValue, extraWaitSemaphore, signalValue);
};

void Indium::TextureView::beginUpdatingPresentationSemaphore(std::shared_ptr<BinarySemaphore> presentationSemaphore) {
	return _original->beginUpdatingPresentationSemaphore(presentationSemaphore);
};

void Indium::TextureView::endUpdatingPresentationSemaphore() {
	return _original->endUpdatingPresentationSemaphore();
};

std::shared_ptr<Indium::BinarySemaphore> Indium::TextureView::synchronizePresentation() {
	return _original->synchronizePresentation();
};

bool Indium::TextureView::isBufferShadow() {
	return _original->isBufferShadow();
};

void Indium::TextureView::recordBufferToImage(VkCommandBuffer commandBuffer) {
	_original->recordBufferToImage(commandBuffer);
};

void Indium::TextureView::recordImageToBuffer(VkCommandBuffer commandBuffer) {
	_original->recordImageToBuffer(commandBuffer);
};

bool Indium::TextureView::mayBeWrittenByShader() {
	return _original->mayBeWrittenByShader();
};

std::shared_ptr<Indium::ConcreteTexture> Indium::TextureView::concreteRoot() const {
	std::shared_ptr<Texture> root = _original;
	while (auto parent = root->parentTexture()) {
		root = parent;
	}
	auto concrete = std::dynamic_pointer_cast<ConcreteTexture>(root);
	if (!concrete) {
		throw std::runtime_error("Invalid usage of replaceRegion or getBytes on a view of a texture that owns no image");
	}
	return concrete;
};

void Indium::TextureView::replaceRegion(Indium::Region region, size_t mipmapLevel, const void* bytes, size_t bytesPerRow) {
	replaceRegion(region, mipmapLevel, 0, bytes, bytesPerRow, 0);
};

void Indium::TextureView::replaceRegion(Indium::Region region, size_t mipmapLevel, size_t slice, const void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	// the view's levels and slices are a range of its texture's, whatever the view's pixel format; texels of a
	// view format of the same size are written as they are
	concreteRoot()->uploadRegion(region, _rootLevel + mipmapLevel, _rootLayer + slice, _pixelFormat, bytes, bytesPerRow, bytesPerImage);
};

void Indium::TextureView::getBytes(Indium::Region region, size_t mipmapLevel, void* bytes, size_t bytesPerRow) {
	getBytes(region, mipmapLevel, 0, bytes, bytesPerRow, 0);
};

void Indium::TextureView::getBytes(Indium::Region region, size_t mipmapLevel, size_t slice, void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	concreteRoot()->downloadRegion(region, _rootLevel + mipmapLevel, _rootLayer + slice, _pixelFormat, bytes, bytesPerRow, bytesPerImage);
};

// PrivateTexture declares these to complete its vtable; the readback that has an
// image to copy from is ConcreteTexture's, which overrides both. Without a
// definition here the vtable slot is unresolved, so every class deriving from
// PrivateTexture without its own override stays abstract -- which is how
// IndiumKit::PrivateDrawable, inheriting PrivateTexture, stopped being
// constructible and took indium_kit and its tests with it.
void Indium::PrivateTexture::getBytes(Indium::Region region, size_t mipmapLevel, void* bytes, size_t bytesPerRow) {
	throw std::runtime_error("TODO: support getBytes on a texture that owns no image");
};

void Indium::PrivateTexture::getBytes(Indium::Region region, size_t mipmapLevel, size_t slice, void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	throw std::runtime_error("TODO: support getBytes on a texture that owns no image");
};

void Indium::TextureView::precommit(std::shared_ptr<Indium::PrivateCommandBuffer> cmdbuf) {
	return _original->precommit(cmdbuf);
};

bool Indium::TextureView::needsExportablePresentationSemaphore() const {
	return _original->needsExportablePresentationSemaphore();
};

Indium::SemaphoreExportKind Indium::TextureView::presentationSemaphoreExport() const {
	return _original->presentationSemaphoreExport();
};

const Indium::TimelineSemaphore& Indium::PrivateTexture::acquire(uint64_t& waitValue, std::shared_ptr<BinarySemaphore>& extraWaitSemaphore, uint64_t& signalValue) {
	std::unique_lock lock(_syncMutex);

	if (_extraWaitSemaphore) {
		extraWaitSemaphore = std::move(_extraWaitSemaphore);
		_extraWaitSemaphore = VK_NULL_HANDLE;
	}

	waitValue = _syncSemaphore->count;

	++_syncSemaphore->count;
	signalValue = _syncSemaphore->count;

	return *_syncSemaphore;
};

void Indium::PrivateTexture::beginUpdatingPresentationSemaphore(std::shared_ptr<BinarySemaphore> presentationSemaphore) {
	_presentationMutex.lock();
	_presentationSemaphore = presentationSemaphore;
};

void Indium::PrivateTexture::endUpdatingPresentationSemaphore() {
	_presentationMutex.unlock();
};

std::shared_ptr<Indium::BinarySemaphore> Indium::PrivateTexture::synchronizePresentation() {
	std::unique_lock lock(_presentationMutex);

	if (_presentationSemaphore) {
		auto sema = std::move(_presentationSemaphore);
		_presentationSemaphore = VK_NULL_HANDLE;
		return sema;
	}

	return nullptr;
};

Indium::PrivateTexture::PrivateTexture(std::shared_ptr<PrivateDevice> device):
	_device(device)
{
	_syncSemaphore = device->getWrappedTimelineSemaphore();
};

std::shared_ptr<Indium::Device> Indium::PrivateTexture::device() {
	return _device;
};

void Indium::PrivateTexture::precommit(std::shared_ptr<Indium::PrivateCommandBuffer> cmdbuf) {
	// do nothing by default
};

bool Indium::PrivateTexture::needsExportablePresentationSemaphore() const {
	// by default, we do not need exportable presentation semaphores
	return false;
};

Indium::SemaphoreExportKind Indium::PrivateTexture::presentationSemaphoreExport() const {
	return needsExportablePresentationSemaphore() ? SemaphoreExportKind::OpaqueFd : SemaphoreExportKind::None;
};

void Indium::PrivateTexture::setExtraWaitSemaphore(std::shared_ptr<BinarySemaphore> semaphore) {
	std::unique_lock lock(_syncMutex);
	_extraWaitSemaphore = std::move(semaphore);
};

//
// concrete texture
//

// DRM_FORMAT_MOD_LINEAR from the Linux kernel's drm_fourcc.h: no tiling, rows one after another.
static constexpr uint64_t drmFormatModifierLinear = 0;

namespace {
	struct LinearPitchRule {
		// the row pitch of a linear image of the texture's width, and the unit every linear row pitch of the format is a multiple of
		size_t pitchOfWidth = 0;
		size_t granularity = 0;
	};

	// The device decides the row pitch of a linear image. Create images (no memory is needed to ask) of growing widths
	// and see which pitches it uses.
	LinearPitchRule linearPitchRule(Indium::PrivateDevice& device, const VkImageCreateInfo& info, size_t bytesPerPixel) {
		auto pitchOf = [&](uint32_t width) -> size_t {
			VkImageCreateInfo probeInfo = info;
			probeInfo.extent.width = width;
			probeInfo.extent.height = 1;
			VkImage probe = VK_NULL_HANDLE;
			if (Indium::DynamicVK::vkCreateImage(device.device(), &probeInfo, nullptr, &probe) != VK_SUCCESS) {
				return 0;
			}
			VkImageSubresource subresource {};
			subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			VkSubresourceLayout layout {};
			Indium::DynamicVK::vkGetImageSubresourceLayout(device.device(), probe, &subresource, &layout);
			Indium::DynamicVK::vkDestroyImage(device.device(), probe, nullptr);
			return layout.rowPitch;
		};

		LinearPitchRule rule;
		rule.pitchOfWidth = pitchOf(info.extent.width);
		if (bytesPerPixel == 0) {
			return rule;
		}
		// rows of up to 1 KiB, in steps of 16 bytes
		for (size_t bytes = 16; bytes <= 1024; bytes += 16) {
			size_t pitch = pitchOf(static_cast<uint32_t>((bytes + bytesPerPixel - 1) / bytesPerPixel));
			if (pitch == 0) {
				return {};
			}
			rule.granularity = std::gcd(rule.granularity, pitch);
		}
		return rule;
	}
}

Indium::ConcreteTexture::ConcreteTexture(std::shared_ptr<PrivateDevice> device, const TextureDescriptor& descriptor,
	const DMABufImport* import, const BufferBacking* backing, const HeapBacking* heapBacking, PeerExport peerExport):
	PrivateTexture(device),
	_descriptor(descriptor)
{
	_storageMode = static_cast<StorageMode>((static_cast<size_t>(_descriptor.resourceOptions) >> 4) & 0xf);
	_imported = import != nullptr;
	const bool exportPeerImage = peerExport == PeerExport::LinearDMA;
	const bool importPeerImage = import && import->vulkanPeerImage;
	if (exportPeerImage || importPeerImage) {
		_peerAdmission = std::make_unique<PeerTextureAdmission>(importPeerImage);
	}
	// a texture over a buffer's memory is ordered the way the buffer is, a heap's texture the way its heap is
	if (backing) {
		_hazardTrackingMode = backing->buffer->hazardTrackingMode();
	} else {
		_hazardTrackingMode = resolveHazardTrackingMode(_descriptor.resourceOptions, heapBacking && heapBacking->heap ? heapBacking->heap->hazardTrackingMode() : HazardTrackingMode::HazardTrackingModeDefault);
	}

	bool isCube = _descriptor.textureType == TextureType::eCube || _descriptor.textureType == TextureType::eCubeArray;

	VkImageCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = textureTypeToVkImageType(_descriptor.textureType);
	info.format = _device->textureVkFormat(_descriptor.pixelFormat);
	// an extended-range texture is a float image of shader values (see extended-range.private.hpp)
	const bool extendedRange = pixelFormatIsExtendedRange(_descriptor.pixelFormat);
	if (extendedRange && info.format == VK_FORMAT_UNDEFINED) {
		throw std::runtime_error("The device cannot hold textures in an extended-range pixel format");
	}
	info.extent.width = _descriptor.width;
	info.extent.height = _descriptor.height;
	info.extent.depth = _descriptor.depth;
	info.mipLevels = _descriptor.mipmapLevelCount;
	info.arrayLayers = _descriptor.arrayLength * (isCube ? 6 : 1);
	info.samples = sampleCountToVk(_descriptor.sampleCount);

	if (_descriptor.textureType == TextureType::eCube || _descriptor.textureType == TextureType::eCubeArray) {
		info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	} else if (_descriptor.textureType == TextureType::e2DArray && _descriptor.width == _descriptor.height && _descriptor.arrayLength >= 6 && _descriptor.sampleCount == 1) {
		// the slices of a square array texture can be viewed as the faces of cube textures
		info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	}

	auto imageAspect = pixelFormatToVkImageAspectFlags(_descriptor.pixelFormat);
	bool isColor = (imageAspect & VK_IMAGE_ASPECT_COLOR_BIT) != 0;
	bool isDepthStencil = (imageAspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;

	// QUIRK: a Depth32Float or Depth32Float_Stencil8 multisample texture can have shared or managed storage. A Vulkan multisample image cannot be
	// mapped, so the image stays in device memory and getBytes reads its samples with a compute pass
	// (MultisampleReadbackKernel). Evidence (tier 2, black-box probes P7 and P8 on macOS 26.1, Apple M1 Pro): Shared
	// 2DMultisample Depth32Float and Depth32Float_Stencil8 textures of four samples are made, an MTKView's
	// depthStencilStorageMode set to Shared gives one, and getBytes on it returns the raw samples (see downloadRegion).
	// Probe P11 shows getBytes on the combined format writes the depth only, as it does for Depth32Float. Other formats
	// are not probed and stay private.
	// Test: depth-get-bytes in indium's tests
	const bool multisampleDepthReadback = _descriptor.sampleCount > 1 && _storageMode != StorageMode::Private
		&& (_descriptor.pixelFormat == PixelFormat::Depth32Float || _descriptor.pixelFormat == PixelFormat::Depth32Float_Stencil8);
	if (_descriptor.sampleCount > 1 && (info.imageType != VK_IMAGE_TYPE_2D || info.mipLevels != 1 || (_storageMode != StorageMode::Private && !multisampleDepthReadback))) {
		throw std::runtime_error("Multisample textures require private 2D storage with one mip level (shared or managed storage only for Depth32Float and Depth32Float_Stencil8)");
	}

	bool canBeLinear = true;

	if (
		// depth-stencil formats don't seem to work with VK_IMAGE_TILING_LINEAR, so we force OPTIMAL instead
		isDepthStencil ||

		// linear textures only support a single mip level
		_descriptor.mipmapLevelCount > 1 || _descriptor.sampleCount > 1 ||

		// the image of an extended-range texture is not laid out like its bytes, and is only reached by copies
		extendedRange
	) {
		canBeLinear = false;
	}

	// A texture with an image of its own is optimally tiled whatever allowGPUOptimizedContents says. The CPU never
	// reaches its memory: replaceRegion, getBytes and the copies of IOSurface-backed textures are transfer commands
	// through a temporary buffer, so the layout of the image cannot be observed and the hint has nothing to choose.
	// A linear image would only restrict it: drivers support fewer formats and usages with linear tiling, it cannot
	// be read as an input attachment, and the NVIDIA driver faults the GPU channel at a draw into a linear color
	// attachment beside a second color attachment. Only an image whose memory another party lays out (the rows of
	// a buffer, an exported or imported DMA-BUF) is linear.
	info.tiling = exportPeerImage ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;

	// A shadow texture is an optimal image of its own that is copied to and from the buffer around the encoders
	// that use it (see BufferBacking); only a texture that shares the buffer's memory is a linear image.
	const bool shadow = backing && backing->shadow;
	const BufferBacking* direct = shadow ? nullptr : backing;

	// The rows of a buffer are a linear image: no tiling, one row after another at a pitch the buffer has to share.
	if (backing) {
		if (!canBeLinear || !isColor || _descriptor.textureType != TextureType::e2D || _descriptor.depth != 1 || _descriptor.arrayLength != 1
			|| pixelFormatIsCompressed(_descriptor.pixelFormat) || pixelFormatToByteCount(_descriptor.pixelFormat) == 0 || import) {
			throw std::runtime_error("A buffer can only back a 2D texture with one level, slice and sample in an uncompressed color format");
		}
		info.tiling = shadow ? VK_IMAGE_TILING_OPTIMAL : VK_IMAGE_TILING_LINEAR;
		if (shadow) {
			// the rows are copied with a row length in texels, and have to lie inside the buffer
			size_t bytesPerPixel = pixelFormatToByteCount(_descriptor.pixelFormat);
			if (backing->bytesPerRow % bytesPerPixel != 0 || backing->bytesPerRow < _descriptor.width * bytesPerPixel
				|| backing->offset + backing->bytesPerRow * (_descriptor.height - 1) + _descriptor.width * bytesPerPixel > backing->buffer->length()) {
				throw std::runtime_error("The buffer cannot back a texture with this size, format and row pitch");
			}
		}
	}

	// An imported DMA-BUF holds one linear 2D color image, described to Vulkan through an explicit
	// DRM format modifier layout (VK_EXT_image_drm_format_modifier).
	VkExternalMemoryImageCreateInfo externalInfo {};
	VkSubresourceLayout planeLayout {};
	VkImageDrmFormatModifierExplicitCreateInfoEXT modifierInfo {};
	if (import) {
		if (_descriptor.textureType != TextureType::e2D || !isColor || !canBeLinear || _descriptor.arrayLength != 1) {
			throw std::runtime_error("A DMA-BUF texture must be a single-level 2D color texture");
		}
		size_t bytesPerPixel = pixelFormatToByteCount(_descriptor.pixelFormat);
		if (bytesPerPixel == 0 || import->bytesPerRow < _descriptor.width * bytesPerPixel || import->offset % bytesPerPixel != 0) {
			throw std::runtime_error("Invalid DMA-BUF layout");
		}

		info.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;

		planeLayout.offset = import->offset;
		planeLayout.size = 0;
		planeLayout.rowPitch = import->bytesPerRow;

		modifierInfo.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT;
		modifierInfo.drmFormatModifier = drmFormatModifierLinear;
		modifierInfo.drmFormatModifierPlaneCount = 1;
		modifierInfo.pPlaneLayouts = &planeLayout;

		externalInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
		externalInfo.pNext = &modifierInfo;
		externalInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

		info.pNext = &externalInfo;
	}

	// A buffer's rows are at the pitch the application chose. A linear image has the pitch the driver chose, so
	// when they differ the image is given the pitch through an explicit DRM format modifier layout instead (see below).
	bool explicitPitch = false;

	constexpr auto knownUsage = TextureUsage::ShaderRead | TextureUsage::ShaderWrite | TextureUsage::RenderTarget
		| TextureUsage::PixelFormatView | TextureUsage::ShaderAtomic;
	if ((static_cast<uint32_t>(descriptor.usage) & ~static_cast<uint32_t>(knownUsage)) != 0) {
		throw std::runtime_error("Unsupported texture usage flags");
	}
	// Without VK_FORMAT_A8_UNORM_KHR, A8Unorm is stored as the red channel of R8 and read through a swizzle that
	// puts it in the alpha. A render pass writes it as an attachment of the R8 image: the pipeline moves the
	// alpha of the fragment's output into the red (OutputClamp::alphaToRed), maps the blend equation and write mask
	// to the red channel, and the clear color's alpha is the red of the clear value. A shader's write to a storage
	// image has no such step, and would put its red where the alpha is expected.
	if (_descriptor.pixelFormat == PixelFormat::A8Unorm && !_device->nativeA8UnormEnabled()
		&& (descriptor.usage & TextureUsage::ShaderWrite) != TextureUsage::Unknown) {
		throw std::runtime_error("A8Unorm textures can only be written by shaders on a device with VK_FORMAT_A8_UNORM_KHR");
	}
	// An sRGB texture that shaders write: Vulkan has no storage image of an sRGB format, so the image is made in the
	// UNORM format with the same layout, which is also a format its sRGB views may have (the image is mutable).
	// The shader writes through a UNORM view and encodes the values itself (the sRGB write flag), and the sRGB views
	// are restricted to the usages other than storage.
	// Test: srgb-shader-write in indium's tests
	if ((descriptor.usage & (TextureUsage::ShaderWrite | TextureUsage::RenderTarget)) != TextureUsage::Unknown && isColor && _descriptor.sampleCount == 1 && !extendedRange
		&& !import && !exportPeerImage && !backing && unormSiblingOfSrgb(info.format) != VK_FORMAT_UNDEFINED) {
		VkFormatProperties siblingProperties {};
		DynamicVK::vkGetPhysicalDeviceFormatProperties(_device->physicalDevice(), unormSiblingOfSrgb(info.format), &siblingProperties);
		auto siblingFeatures = info.tiling == VK_IMAGE_TILING_OPTIMAL ? siblingProperties.optimalTilingFeatures : siblingProperties.linearTilingFeatures;
		if (siblingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
			_storageImageFormat = unormSiblingOfSrgb(info.format);
			info.format = _storageImageFormat;
			info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
			_mutableFormat = true;
		}
	}
	// Views of other pixel formats of the same texel size need an image that may be viewed as them. An
	// unspecified usage is not narrowed down, so it keeps that possibility open as well.
	if (!import && !exportPeerImage && isColor && _descriptor.sampleCount == 1 && !extendedRange
		&& ((descriptor.usage & TextureUsage::PixelFormatView) != TextureUsage::Unknown || descriptor.usage == TextureUsage::Unknown)) {
		info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
		_mutableFormat = true;
	}
	// MSL ulong atomics use the bits of both RG32Uint components as one 64-bit value.
	bool atomic64 = descriptor.pixelFormat == PixelFormat::RG32Uint
		&& (descriptor.usage & TextureUsage::ShaderAtomic) != TextureUsage::Unknown;
	if (atomic64) {
		if (import || exportPeerImage) {
			throw std::runtime_error("R64_UINT atomic views are not supported for imported or exported textures");
		}
		info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
		_mutableFormat = true;
	}
	// A driver that lays an image out by the formats it can be viewed as (compression, tiling) has to assume any
	// compatible format when it is not told which, so tell it. Core since Vulkan 1.2, which Indium requires.
	std::vector<VkFormat> viewFormats;
	VkImageFormatListCreateInfo formatList {};
	if (_mutableFormat) {
		viewFormats = viewFormatList(_descriptor.pixelFormat, [&](PixelFormat pixelFormat) -> std::optional<VkFormat> {
			VkFormat format = VK_FORMAT_UNDEFINED;
			try {
				format = _device->textureVkFormat(pixelFormat);
			} catch (const BadEnumValue&) {
				return std::nullopt;
			}
			if (format == VK_FORMAT_UNDEFINED) {
				return std::nullopt;
			}
			VkFormatProperties properties {};
			DynamicVK::vkGetPhysicalDeviceFormatProperties(_device->physicalDevice(), format, &properties);
			auto tilingFeatures = info.tiling == VK_IMAGE_TILING_OPTIMAL ? properties.optimalTilingFeatures : properties.linearTilingFeatures;
			if (tilingFeatures == 0) {
				return std::nullopt;
			}
			return format;
		});
		// the image's own format is a view format as well as the sRGB one the texture is described with
		if (_storageImageFormat != VK_FORMAT_UNDEFINED && std::find(viewFormats.begin(), viewFormats.end(), _storageImageFormat) == viewFormats.end()) {
			viewFormats.push_back(_storageImageFormat);
		}
		if (atomic64) viewFormats.push_back(VK_FORMAT_R64_UINT);
		formatList.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
		formatList.viewFormatCount = viewFormats.size();
		formatList.pViewFormats = viewFormats.data();
	}
	if (heapBacking) {
		// a heap's memory may be given to several resources at once (placement heaps, makeAliasable())
		info.flags |= VK_IMAGE_CREATE_ALIAS_BIT;
	}
	VkFormatProperties formatProperties {};
	DynamicVK::vkGetPhysicalDeviceFormatProperties(_device->physicalDevice(), info.format, &formatProperties);
	auto features = info.tiling == VK_IMAGE_TILING_OPTIMAL ? formatProperties.optimalTilingFeatures : formatProperties.linearTilingFeatures;
	bool unknownUsage = descriptor.usage == TextureUsage::Unknown;
	info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if ((descriptor.usage & TextureUsage::ShaderAtomic) != TextureUsage::Unknown) {
		if (atomic64) {
			VkFormatProperties atomicProperties {};
			DynamicVK::vkGetPhysicalDeviceFormatProperties(_device->physicalDevice(), VK_FORMAT_R64_UINT, &atomicProperties);
			auto atomicFeatures = info.tiling == VK_IMAGE_TILING_OPTIMAL ? atomicProperties.optimalTilingFeatures : atomicProperties.linearTilingFeatures;
			if (!(atomicFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
				throw std::runtime_error("R64_UINT does not support VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT");
			}
			if (_device->shaderCapabilityFeatures().shaderImageInt64Atomics
				&& !(atomicFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT)) {
				throw std::runtime_error("R64_UINT does not support VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT");
			}
		} else if (!(features & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT)
			|| (descriptor.pixelFormat != PixelFormat::R32Uint && descriptor.pixelFormat != PixelFormat::R32Sint)) {
			throw std::runtime_error("The texture format does not support VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT for Metal");
		}
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	}
	if ((descriptor.usage & TextureUsage::ShaderRead) != TextureUsage::Unknown ||
		(unknownUsage && (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) {
		info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
	}
	// QUIRK: a block-compressed texture created with RenderTarget or ShaderWrite usage is made, without that
	// usage, instead of being refused. Such a format can be neither rendered to nor written by a shader, so
	// the bits can only be a blanket default of the application, which a texture that is only ever sampled
	// never contradicts. Evidence (tier 5, inference): applications that ask for these bits on every
	// texture, BC1, BC3 and BC7 ones included, run on macOS; the Metal documentation lists the compressed
	// formats as unrenderable but does not say that creating one with the bits fails. Not observed on a
	// Mac (no Metal device was available); accepted by the maintainer on that basis.
	// Test: compressed_texture_usage in the guest tests of darling-metal
	const bool compressedFormat = isColor && pixelFormatIsCompressed(_descriptor.pixelFormat);
	// QUIRK: a multisample texture created with ShaderWrite usage is made, without that usage, instead of being
	// refused. The Metal Shading Language Specification (the texture type sections) gives texture2d_ms,
	// texture2d_ms_array and depth2d_ms read access only, so no shader can write one and the bit has no effect
	// a program could observe. That creating one succeeds is the undocumented part. Evidence for it (tier 5,
	// inference): WebKit's ANGLE Metal backend, which
	// ships with macOS, asks for ShaderWrite on every multisample renderbuffer of a shader-writable format
	// (mtl_resources.mm, Texture::MakeTexture), so creating such a texture succeeds on macOS; the Metal
	// documentation does not say that it fails. Not observed on a Mac (no Metal device was available).
	// Test: multisample-shader-write in indium's tests
	// QUIRK: a depth or stencil texture created with ShaderWrite usage is made, without that usage, instead of being
	// refused. No shader writes a depth or stencil image as a storage image (Metal lists the depth and stencil
	// formats as not writable), so the bit can only be a default of the application. Evidence (tier 5, inference):
	// Apple's Chess sample (the Metal renderer of Chess 3.18) sets ShaderWrite in the usage of the depth texture of
	// its MTKView and runs on macOS, so creating such a texture succeeds there; the Metal documentation does not say
	// that it fails. Not observed on a Mac (no Metal device was available).
	// Test: depth-shader-write in indium's tests
	const bool multisample = _descriptor.sampleCount > 1;
	if (multisampleDepthReadback) {
		// the readback pass fetches the samples through a sampled view
		if (!(features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
			throw std::runtime_error("The device cannot sample a multisample depth texture, which getBytes needs");
		}
		info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
	}
	if ((descriptor.usage & TextureUsage::ShaderWrite) != TextureUsage::Unknown && !compressedFormat && !multisample && !isDepthStencil) {
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	} else if ((descriptor.usage & TextureUsage::RenderTarget) != TextureUsage::Unknown && !compressedFormat && !multisample && !isDepthStencil
		&& (features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
		// Tile functions reach render targets as storage images between two render passes.
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	} else if (unknownUsage && _descriptor.sampleCount == 1 && (_descriptor.pixelFormat != PixelFormat::A8Unorm || _device->nativeA8UnormEnabled()) && (features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	}
	// the rounding pass that follows rendering to an extended-range texture writes its image
	if (extendedRange && _descriptor.sampleCount == 1) {
		info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	}
	if (((descriptor.usage & TextureUsage::RenderTarget) != TextureUsage::Unknown || unknownUsage) && !compressedFormat) {
		if (isColor && (!unknownUsage || (features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))) {
			info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
			// A render target that a pass reads while it writes it (framebuffer fetch, [[color(n)]]) is an input
			// attachment. The bit is given to the color render targets that can have it (multisample ones when the
			// device can run fragment functions for each sample), and not to
			// every texture: a view of an image the device made without it cannot be read that way, which the
			// render pass reports. It changes neither the size nor the alignment of the image on the drivers
			// it was measured on (llvmpipe, NVIDIA). Extended-range targets are rounded by a compute pass
			// after rendering and their codes are not what a function would read; images with a fixed layout
			// (linear, imported) are left as they are.
			if ((_descriptor.sampleCount == 1 || _device->sampleRateShadingEnabled()) && !extendedRange && !import && !direct && info.tiling == VK_IMAGE_TILING_OPTIMAL) {
				VkImageFormatProperties inputProperties {};
				if (DynamicVK::vkGetPhysicalDeviceImageFormatProperties(_device->physicalDevice(), info.format, info.imageType, info.tiling,
					info.usage | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT, info.flags, &inputProperties) == VK_SUCCESS) {
					info.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
					_inputAttachment = true;
				}
			}
		} else if (isDepthStencil && (!unknownUsage || (features & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
			info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		}
	}
	_imageUsage = info.usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE; // TODO: check if this should be "concurrent" instead. i think we're good, though.
	info.queueFamilyIndexCount = 0;
	info.pQueueFamilyIndices = nullptr;
	// the pixels of a buffer-backed texture are already in memory, which only the preinitialized layout keeps
	info.initialLayout = direct ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_UNDEFINED;

	if (direct && info.tiling == VK_IMAGE_TILING_LINEAR && !import) {
		auto rule = linearPitchRule(*_device, info, pixelFormatToByteCount(_descriptor.pixelFormat));
		// A driver may accept a pitch of its own choosing for an image with an explicit layout and still lay the rows
		// out at a pitch it prefers, so only a pitch the linear images of the format themselves can have is asked for.
		if (rule.granularity != 0 && rule.pitchOfWidth != direct->bytesPerRow && direct->bytesPerRow % rule.granularity == 0
			&& direct->bytesPerRow >= rule.pitchOfWidth && !!(_device->features() & PrivateDevice::Feature::ImageDRMFormatModifier)) {
			explicitPitch = true;
			info.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
			planeLayout.offset = 0;
			planeLayout.size = 0;
			planeLayout.rowPitch = direct->bytesPerRow;
			modifierInfo.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT;
			modifierInfo.drmFormatModifier = drmFormatModifierLinear;
			modifierInfo.drmFormatModifierPlaneCount = 1;
			modifierInfo.pPlaneLayouts = &planeLayout;
			info.pNext = &modifierInfo;
		}
	}

	if (exportPeerImage) {
		if (!canBeLinear || !isColor || DMABufImage::fourccForFormat(info.format) == 0) {
			throw std::runtime_error("No linear DMA-BUF export for this texture format");
		}
		DMABufImage::Descriptor exportDescriptor {};
		exportDescriptor.format = info.format;
		exportDescriptor.width = info.extent.width;
		exportDescriptor.height = info.extent.height;
		exportDescriptor.usage = info.usage;
		exportDescriptor.modifiers = { drmFormatModifierLinear };
		std::string exportFailure;
		_peerExport = DMABufImage::createForLinearVulkanPeer(_device, exportDescriptor, &exportFailure);
		if (!_peerExport) {
			throw std::runtime_error(exportFailure);
		}
		const auto& exported = _peerExport->exported();
		const auto rowBytes = static_cast<uint64_t>(info.extent.width) * pixelFormatToByteCount(_descriptor.pixelFormat);
		if (!rowBytes || exported.pitch < rowBytes || exported.offset > exported.size ||
			rowBytes > exported.size - exported.offset ||
			info.extent.height - 1 > (exported.size - exported.offset - rowBytes) / exported.pitch) {
			throw std::runtime_error("The exported texture bytes do not fit its DMA-BUF layout (offset " +
				std::to_string(exported.offset) + ", pitch " + std::to_string(exported.pitch) +
				", allocation size " + std::to_string(exported.size) + ")");
		}

		_image = _peerExport->image();
		_requiredSize = exported.size;
		_hazardRange = HazardRange::memory(_peerExport->memory(), 0, exported.size);
		const VkImageSubresourceRange range { imageAspect, 0, 1, 0, 1 };
		initializeImageLayout(VK_IMAGE_LAYOUT_UNDEFINED, range);
		initializeImageViews(range);
		return;
	}

	// What the device reports a texture of this type, format, tiling and usage can be at most. A size beyond it is
	// refused here, because vkCreateImage is not required to fail gracefully for it.
	auto withinImageLimits = [&](const VkImageFormatProperties& limits) {
		return limits.maxExtent.width >= info.extent.width
			&& limits.maxExtent.height >= info.extent.height
			&& limits.maxExtent.depth >= info.extent.depth
			&& limits.maxMipLevels >= info.mipLevels
			&& limits.maxArrayLayers >= info.arrayLayers;
	};

	if (explicitPitch) {
		VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifierQuery {};
		modifierQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT;
		modifierQuery.drmFormatModifier = drmFormatModifierLinear;
		modifierQuery.sharingMode = info.sharingMode;

		VkPhysicalDeviceImageFormatInfo2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
		query.pNext = &modifierQuery;
		query.format = info.format;
		query.type = info.imageType;
		query.tiling = info.tiling;
		query.usage = info.usage;
		query.flags = info.flags;

		VkImageFormatProperties2 properties {};
		properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
		auto status = DynamicVK::vkGetPhysicalDeviceImageFormatProperties2(_device->physicalDevice(), &query, &properties);
		if (status != VK_SUCCESS || !withinImageLimits(properties.imageFormatProperties)) {
			throw std::runtime_error("The device cannot make a linear image with this format and usage at the pitch of the buffer");
		}
	} else if (import) {
		VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifierQuery {};
		modifierQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT;
		modifierQuery.drmFormatModifier = drmFormatModifierLinear;
		modifierQuery.sharingMode = info.sharingMode;

		VkPhysicalDeviceExternalImageFormatInfo externalQuery {};
		externalQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
		externalQuery.pNext = &modifierQuery;
		externalQuery.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

		VkPhysicalDeviceImageFormatInfo2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
		query.pNext = &externalQuery;
		query.format = info.format;
		query.type = info.imageType;
		query.tiling = info.tiling;
		query.usage = info.usage;
		query.flags = info.flags;

		VkExternalImageFormatProperties externalProperties {};
		externalProperties.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;

		VkImageFormatProperties2 properties {};
		properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
		properties.pNext = &externalProperties;

		auto status = DynamicVK::vkGetPhysicalDeviceImageFormatProperties2(_device->physicalDevice(), &query, &properties);
		if (status != VK_SUCCESS
			|| !(externalProperties.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)
			|| !withinImageLimits(properties.imageFormatProperties)) {
			throw std::runtime_error("The device cannot import a linear DMA-BUF image with this format and usage");
		}
	} else {
		VkImageFormatProperties properties {};
		auto status = DynamicVK::vkGetPhysicalDeviceImageFormatProperties(_device->physicalDevice(), info.format,
			info.imageType, info.tiling, info.usage, info.flags, &properties);
		if (status != VK_SUCCESS || !(properties.sampleCounts & info.samples)) {
			throw std::runtime_error("Texture format, usage or sample count is unsupported by the device");
		}
		if (!withinImageLimits(properties)) {
			throw std::runtime_error("Texture size, mip level count or array length is beyond what the device supports");
		}
	}

	if (formatList.viewFormatCount != 0) {
		formatList.pNext = info.pNext;
		info.pNext = &formatList;
	}

	_imageTiling = info.tiling;
	if (DynamicVK::vkCreateImage(_device->device(), &info, nullptr, &_image) != VK_SUCCESS) {
		if (import) {
			throw std::runtime_error("The DMA-BUF image could not be created");
		}
		if (direct) {
			throw std::runtime_error("The device cannot make an image at the pitch of the buffer");
		}
		throw std::runtime_error("The device could not create the image");
	}

	if (import) {
		// The image must lie where the DMA-BUF's rows are. A driver may lay a linear image out at a pitch of its
		// own (a larger alignment) instead of the one given, and then every row after the first is read from the
		// wrong place. A texture that cannot show the rows as they are is refused, so that its creator falls back
		// to a copy.
		VkImageSubresource subresource {};
		subresource.aspectMask = VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT;
		VkSubresourceLayout layout {};
		DynamicVK::vkGetImageSubresourceLayout(_device->device(), _image, &subresource, &layout);
		if (layout.offset != import->offset || layout.rowPitch != import->bytesPerRow) {
			DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
			_image = VK_NULL_HANDLE;
			throw std::runtime_error("The device lays the DMA-BUF image out with another row pitch");
		}
	}

	VkMemoryRequirements reqs;

	DynamicVK::vkGetImageMemoryRequirements(_device->device(), _image, &reqs);

	if (heapBacking && heapBacking->query) {
		// only the requirements were wanted; the destructor destroys the image
		*heapBacking->query = reqs;
		return;
	}

	_requiredSize = reqs.size;

	VkDeviceSize memoryOffset = 0;
	if (heapBacking) {
		_heapAllocation = heapBacking->heap->reserve(reqs, heapBacking->offset);
		if (!_heapAllocation) {
			DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
			_image = VK_NULL_HANDLE;
			throw std::runtime_error("The heap cannot place the texture");
		}
		_requiredSize = _heapAllocation->size();
		auto heapMemoryOffset = heapBacking->heap->memoryOffset(_heapAllocation->offset());
		DynamicVK::vkBindImageMemory(_device->device(), _image, heapBacking->heap->memory(), heapMemoryOffset);
		_hazardRange = HazardRange::memory(heapBacking->heap->memory(), heapMemoryOffset, heapMemoryOffset + reqs.size);
	} else if (direct) {
		// The image has to lie where the buffer's rows are: at the pitch the buffer was laid out with, at an
		// offset the image can be bound at, in a memory type it can use, and inside the buffer's memory.
		VkImageSubresource subresource {};
		subresource.aspectMask = explicitPitch ? VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT : VK_IMAGE_ASPECT_COLOR_BIT;
		VkSubresourceLayout layout {};
		DynamicVK::vkGetImageSubresourceLayout(_device->device(), _image, &subresource, &layout);

		auto& buffer = direct->buffer;
		size_t bytesPerPixel = pixelFormatToByteCount(_descriptor.pixelFormat);
		size_t lastRowEnd = direct->offset + direct->bytesPerRow * (_descriptor.height - 1) + _descriptor.width * bytesPerPixel;
		VkDeviceSize bindOffset = buffer->memoryOffset() + direct->offset;
		bool fits = layout.offset == 0
			&& layout.rowPitch == direct->bytesPerRow
			&& (reqs.memoryTypeBits & (1u << buffer->memoryTypeIndex())) != 0
			&& reqs.alignment != 0 && bindOffset % reqs.alignment == 0
			&& lastRowEnd <= buffer->length()
			&& direct->offset + reqs.size <= buffer->memorySize();
		if (!fits) {
			DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
			throw std::runtime_error("The buffer cannot back a texture with this size, format and row pitch");
		}

		// the buffer's memory is not this texture's to free
		_backingBuffer = buffer;
		_backingOffset = direct->offset;
		_backingBytesPerRow = direct->bytesPerRow;
		_memory = VK_NULL_HANDLE;
		DynamicVK::vkBindImageMemory(_device->device(), _image, buffer->memory(), bindOffset);
		_hazardRange = HazardRange::memory(buffer->memory(), bindOffset, bindOffset + reqs.size);
	} else if (import) {
		// An imported DMA-BUF is a dedicated allocation of its own, bound at offset 0 and freed
		// directly; it never comes from or goes back to the memory pool.
		if (!importMemory(*import, reqs)) {
			DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
			throw std::runtime_error("The DMA-BUF could not be imported");
		}
		DynamicVK::vkBindImageMemory(_device->device(), _image, _memory, 0);
		_hazardRange = HazardRange::memory(_memory, 0, reqs.size);
	} else {
		auto cacheMode = static_cast<CPUCacheMode>(static_cast<size_t>(_descriptor.resourceOptions) & 0xf);
		// The memory of an optimally tiled image is never mapped: replaceRegion and getBytes go through a
		// temporary buffer. So it is placed like private storage, in device-local memory, whatever the storage
		// mode: host-visible memory would only put the image in system memory the GPU reads over the bus, or in
		// the small host-visible window of a discrete GPU's memory. (Some drivers, NVIDIA among them, allow
		// host-visible memory for linear images only.)
		size_t targetIndex = _device->findMemoryType(reqs.memoryTypeBits,
			info.tiling == VK_IMAGE_TILING_OPTIMAL ? StorageMode::Private : _storageMode, cacheMode);

		if (targetIndex == SIZE_MAX) {
			throw std::runtime_error("No suitable memory region found for image with requested storage mode");
		}

		auto kind = info.tiling == VK_IMAGE_TILING_LINEAR ? MemoryPool::Kind::LinearImage : MemoryPool::Kind::OptimalImage;
		try {
			_allocation = _device->memoryPool().allocate(_device->device(), targetIndex, reqs, kind);
		} catch (...) {
			DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
			throw;
		}
		_memory = _allocation.memory;
		memoryOffset = _allocation.offset;
	}

	if (!direct && !heapBacking && !import) {
		_device->memoryPool().bindImage(_device->device(), _image, _allocation);
		_hazardRange = HazardRange::memory(_memory, memoryOffset, memoryOffset + reqs.size);
	}

	if (shadow) {
		_backingBuffer = backing->buffer;
		_backingOffset = backing->offset;
		_backingBytesPerRow = backing->bytesPerRow;
		_shadow = true;
		_device->noteBufferShadowTexture();
	}

	const VkImageSubresourceRange range {
		imageAspect, 0, static_cast<uint32_t>(_descriptor.mipmapLevelCount),
		0, static_cast<uint32_t>(_descriptor.arrayLength * (isCube ? 6 : 1)),
	};
	if (!isVulkanPeerImage()) {
		initializeImageLayout(info.initialLayout, range);
	}
	initializeImageViews(range);
}

void Indium::ConcreteTexture::initializeImageViews(const VkImageSubresourceRange& range)
{
	bool atomic64 = _descriptor.pixelFormat == PixelFormat::RG32Uint
		&& (_descriptor.usage & TextureUsage::ShaderAtomic) != TextureUsage::Unknown;
	VkImageViewCreateInfo info2 {};
	info2.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info2.image = _image;
	info2.viewType = textureTypeToVkImageViewType(_descriptor.textureType);
	info2.format = _device->textureVkFormat(_descriptor.pixelFormat);
	info2.components.r = textureSwizzleToVkComponentSwizzle(_descriptor.swizzle.red);
	info2.components.g = textureSwizzleToVkComponentSwizzle(_descriptor.swizzle.green);
	info2.components.b = textureSwizzleToVkComponentSwizzle(_descriptor.swizzle.blue);
	info2.components.a = textureSwizzleToVkComponentSwizzle(_descriptor.swizzle.alpha);
	info2.subresourceRange = range;

	// The ordinary view may lack storage support even when its compatible view has it.
	bool restrictStorage = _storageImageFormat != VK_FORMAT_UNDEFINED;
	if (atomic64) {
		VkFormatProperties properties {};
		DynamicVK::vkGetPhysicalDeviceFormatProperties(_device->physicalDevice(), info2.format, &properties);
		auto features = hasLinearImage() ? properties.linearTilingFeatures : properties.optimalTilingFeatures;
		restrictStorage = !(features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
	}
	VkImageViewUsageCreateInfo viewUsage {};
	if (restrictStorage) {
		viewUsage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
		viewUsage.usage = _imageUsage & ~VK_IMAGE_USAGE_STORAGE_BIT;
		info2.pNext = &viewUsage;
	}

	if (DynamicVK::vkCreateImageView(_device->device(), &info2, nullptr, &_imageView) != VK_SUCCESS) {
		if (atomic64) {
			releaseImage();
			throw std::runtime_error("Vulkan rejected the RG32Uint view of an R64_UINT atomic texture");
		}
		abort();
	}

	if (atomic64) {
		VkImageViewUsageCreateInfo atomicUsage {};
		atomicUsage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
		atomicUsage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
		auto atomicInfo = info2;
		atomicInfo.pNext = &atomicUsage;
		atomicInfo.format = VK_FORMAT_R64_UINT;
		atomicInfo.components = {};
		atomicInfo.subresourceRange.levelCount = 1;
		if (DynamicVK::vkCreateImageView(_device->device(), &atomicInfo, nullptr, &_atomic64ImageView) != VK_SUCCESS) {
			releaseImage();
			throw std::runtime_error("Vulkan rejected the R64_UINT texture atomic view");
		}
	}

	_sampledImageView = createSampledImageView(*_device, info2, _descriptor.pixelFormat, _descriptor.swizzle);
	_faceArrayView = createFaceArrayView(*_device, info2, _descriptor.pixelFormat, _descriptor.swizzle);

	if (_storageImageFormat != VK_FORMAT_UNDEFINED) {
		// the view the shader writes through: the UNORM format, never swizzled
		VkImageViewCreateInfo storageInfo = info2;
		storageInfo.pNext = nullptr;
		storageInfo.format = _storageImageFormat;
		storageInfo.components = {};
		if (DynamicVK::vkCreateImageView(_device->device(), &storageInfo, nullptr, &_storageImageView) != VK_SUCCESS) {
			abort();
		}
	}
}

void Indium::ConcreteTexture::initializeImageLayout(VkImageLayout initialLayout, const VkImageSubresourceRange& range)
{
	// the one-shot command pool is shared by every thread that uploads or reads back
	std::unique_lock oneshotLock(_device->oneshotCommandPoolMutex());
	VkCommandBufferAllocateInfo cmdBufAllocInfo {};
	cmdBufAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmdBufAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmdBufAllocInfo.commandPool = _device->oneshotCommandPool();
	cmdBufAllocInfo.commandBufferCount = 1;

	VkCommandBuffer cmdBuf;
	if (DynamicVK::vkAllocateCommandBuffers(_device->device(), &cmdBufAllocInfo, &cmdBuf) != VK_SUCCESS) {
		// TODO
		abort();
	}

	VkCommandBufferBeginInfo cmdBufBeginInfo {};
	cmdBufBeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	cmdBufBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

	DynamicVK::vkBeginCommandBuffer(cmdBuf, &cmdBufBeginInfo);

	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_NONE;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = initialLayout;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = _image;
	barrier.subresourceRange = range;

	DynamicVK::vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_NONE, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	DynamicVK::vkEndCommandBuffer(cmdBuf);

	// The transition runs after every command buffer already submitted on the queue, which can take seconds (a CPU
	// driver, a long dispatch), and Metal sets no limit on how long creating a texture may wait for the GPU.
	// On a lost device the texture is still made without its layout: no command that would use it runs any more,
	// as command buffers complete with an error (see PrivateDevice::deviceLost()).
	submitAndWait(*_device, cmdBuf);

	DynamicVK::vkFreeCommandBuffers(_device->device(), _device->oneshotCommandPool(), 1, &cmdBuf);
	oneshotLock.unlock();
}

// Imports the DMA-BUF as the dedicated memory of `_image` (VK_KHR_external_memory_fd,
// VK_EXT_external_memory_dma_buf). The image is created with VK_IMAGE_LAYOUT_UNDEFINED, as external
// images must be, and moved to the general layout like every other texture. With the linear
// modifier there is no compression or tiling metadata that such a transition could reset.
bool Indium::ConcreteTexture::importMemory(const DMABufImport& import, const VkMemoryRequirements& reqs) {
	// The image must fit in the buffer, whose size is where a DMA-BUF descriptor seeks to at its end
	// (Linux kernel DMA-BUF documentation).
	off_t bufferSize = lseek(import.fd, 0, SEEK_END);
	if (bufferSize <= 0 || static_cast<uint64_t>(bufferSize) < reqs.size
		|| import.offset + import.bytesPerRow * (_descriptor.height - 1) + _descriptor.width * pixelFormatToByteCount(_descriptor.pixelFormat) > static_cast<uint64_t>(bufferSize)) {
		return false;
	}

	VkMemoryFdPropertiesKHR fdProperties {};
	fdProperties.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
	if (DynamicVK::vkGetMemoryFdPropertiesKHR(_device->device(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, import.fd, &fdProperties) != VK_SUCCESS) {
		return false;
	}

	uint32_t typeBits = reqs.memoryTypeBits & fdProperties.memoryTypeBits;
	if (typeBits == 0) {
		return false;
	}

	// A successful import takes ownership of the descriptor it is given.
	int fd = fcntl(import.fd, F_DUPFD_CLOEXEC, 0);
	if (fd < 0) {
		return false;
	}

	VkMemoryDedicatedAllocateInfo dedicatedInfo {};
	dedicatedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicatedInfo.image = _image;

	VkImportMemoryFdInfoKHR importInfo {};
	importInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
	importInfo.pNext = &dedicatedInfo;
	importInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
	importInfo.fd = fd;

	VkMemoryAllocateInfo allocateInfo {};
	allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocateInfo.pNext = &importInfo;
	// The whole buffer, not only the image: GPUs work on blocks of rows and touch the rest of the last block, for
	// which the buffer's maker leaves room after the image. A driver doesn't count those rows in the image's
	// requirements, and if they aren't mapped, the access is a page fault that loses the device (NVIDIA's driver
	// with a multisample resolve). The Vulkan spec asks a dedicated allocation for at least the image's
	// requirements (VUID-VkMemoryDedicatedAllocateInfo-image-02964).
	allocateInfo.allocationSize = static_cast<VkDeviceSize>(bufferSize);
	allocateInfo.memoryTypeIndex = __builtin_ctz(typeBits);

	if (DynamicVK::vkAllocateMemory(_device->device(), &allocateInfo, nullptr, &_memory) != VK_SUCCESS) {
		close(fd);
		return false;
	}
	return true;
};

VkImageView Indium::ConcreteTexture::sampledImageView() {
	return _sampledImageView ? _sampledImageView : _imageView;
};

VkImageView Indium::ConcreteTexture::fetchImageView() {
	return _faceArrayView ? _faceArrayView : sampledImageView();
};

Indium::ConcreteTexture::~ConcreteTexture() {
	releaseImage();
};

void Indium::ConcreteTexture::releaseImage() {
	if (_atomic64ImageView) {
		DynamicVK::vkDestroyImageView(_device->device(), _atomic64ImageView, nullptr);
	}
	if (_storageImageView) {
		DynamicVK::vkDestroyImageView(_device->device(), _storageImageView, nullptr);
	}
	if (_faceArrayView) {
		DynamicVK::vkDestroyImageView(_device->device(), _faceArrayView, nullptr);
	}
	if (_sampledImageView) {
		DynamicVK::vkDestroyImageView(_device->device(), _sampledImageView, nullptr);
	}
	DynamicVK::vkDestroyImageView(_device->device(), _imageView, nullptr);
	if (_peerExport) {
		// The backing owns the image, memory and export descriptor.
		return;
	}
	DynamicVK::vkDestroyImage(_device->device(), _image, nullptr);
	if (_allocation.memory != VK_NULL_HANDLE) {
		_device->memoryPool().free(_device->device(), _allocation);
	} else if (_memory != VK_NULL_HANDLE) {
		// imported DMA-BUF memory (importMemory), not from the pool
		DynamicVK::vkFreeMemory(_device->device(), _memory, nullptr);
	}
};

Indium::TextureType Indium::ConcreteTexture::textureType() const {
	return _descriptor.textureType;
};

Indium::PixelFormat Indium::ConcreteTexture::pixelFormat() const {
	return _descriptor.pixelFormat;
};

size_t Indium::ConcreteTexture::width() const {
	return _descriptor.width;
};

size_t Indium::ConcreteTexture::height() const {
	return _descriptor.height;
};

size_t Indium::ConcreteTexture::depth() const {
	return _descriptor.depth;
};

size_t Indium::ConcreteTexture::mipmapLevelCount() const {
	return _descriptor.mipmapLevelCount;
};

size_t Indium::ConcreteTexture::arrayLength() const {
	return _descriptor.arrayLength;
};

size_t Indium::ConcreteTexture::vulkanArrayLength() const {
	switch (_descriptor.textureType) {
		case TextureType::eCube:
		case TextureType::eCubeArray:
			return 6 * _descriptor.arrayLength;
		default:
			return _descriptor.arrayLength;
	}
};

size_t Indium::ConcreteTexture::sampleCount() const {
	return _descriptor.sampleCount;
};

bool Indium::ConcreteTexture::framebufferOnly() const {
	return false;
};

Indium::TextureUsage Indium::ConcreteTexture::usage() const {
	return _descriptor.usage;
};

bool Indium::ConcreteTexture::allowGPUOptimizedContents() const {
	return _descriptor.allowGPUOptimizedContents;
};

bool Indium::ConcreteTexture::shareable() const {
	return isVulkanPeerImage();
};

Indium::TextureSwizzleChannels Indium::ConcreteTexture::swizzle() const {
	return _descriptor.swizzle;
};

VkImageView Indium::ConcreteTexture::imageView() {
	return _imageView;
};

VkImage Indium::ConcreteTexture::image() {
	return _image;
};

VkImageLayout Indium::ConcreteTexture::imageLayout() {
	return VK_IMAGE_LAYOUT_GENERAL;
};

std::shared_ptr<Indium::Buffer> Indium::ConcreteTexture::buffer() const {
	return _backingBuffer;
};

size_t Indium::ConcreteTexture::bufferOffset() const {
	return _backingOffset;
};

size_t Indium::ConcreteTexture::bufferBytesPerRow() const {
	return _backingBytesPerRow;
};

VkFormat Indium::ConcreteTexture::imageFormat() {
	if (_storageImageFormat != VK_FORMAT_UNDEFINED) {
		return _storageImageFormat;
	}
	return _device->textureVkFormat(_descriptor.pixelFormat);
};

bool Indium::ConcreteTexture::imageIsMutableFormat() {
	return _mutableFormat;
};

bool Indium::ConcreteTexture::canBeInputAttachment() {
	return _inputAttachment;
};

bool Indium::ConcreteTexture::isBufferShadow() {
	return _shadow;
};

bool Indium::ConcreteTexture::mayBeWrittenByShader() {
	return (_descriptor.usage & TextureUsage::ShaderWrite) != TextureUsage::Unknown;
};

void Indium::ConcreteTexture::recordBufferToImage(VkCommandBuffer commandBuffer) {
	size_t bytesPerPixel = pixelFormatToByteCount(_descriptor.pixelFormat);

	// what earlier commands wrote to the buffer has to be there before the copy reads it
	VkMemoryBarrier memoryBarrier {};
	memoryBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	memoryBarrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	memoryBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = _image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &memoryBarrier, 0, nullptr, 1, &barrier);

	VkBufferImageCopy copyInfo {};
	copyInfo.bufferOffset = _backingOffset + _backingBuffer->bufferOffset();
	copyInfo.bufferRowLength = _backingBytesPerRow / bytesPerPixel;
	copyInfo.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageExtent = { static_cast<uint32_t>(_descriptor.width), static_cast<uint32_t>(_descriptor.height), 1 };
	DynamicVK::vkCmdCopyBufferToImage(commandBuffer, _backingBuffer->buffer(), _image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyInfo);

	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
};

void Indium::ConcreteTexture::recordImageToBuffer(VkCommandBuffer commandBuffer) {
	size_t bytesPerPixel = pixelFormatToByteCount(_descriptor.pixelFormat);

	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = _image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	VkBufferImageCopy copyInfo {};
	copyInfo.bufferOffset = _backingOffset + _backingBuffer->bufferOffset();
	copyInfo.bufferRowLength = _backingBytesPerRow / bytesPerPixel;
	copyInfo.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageExtent = { static_cast<uint32_t>(_descriptor.width), static_cast<uint32_t>(_descriptor.height), 1 };
	DynamicVK::vkCmdCopyImageToBuffer(commandBuffer, _image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, _backingBuffer->buffer(), 1, &copyInfo);

	// later commands, and the host once the command buffer has completed, see the rows
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcAccessMask = 0;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	VkMemoryBarrier memoryBarrier {};
	memoryBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	memoryBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	memoryBarrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memoryBarrier, 0, nullptr, 1, &barrier);
};

void Indium::ConcreteTexture::replaceRegion(Indium::Region region, size_t mipmapLevel, const void* bytes, size_t bytesPerRow) {
	return replaceRegion(region, mipmapLevel, 0, bytes, bytesPerRow, 0);
};

void Indium::ConcreteTexture::replaceRegion(Indium::Region region, size_t mipmapLevel, size_t slice, const void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	uploadRegion(region, mipmapLevel, slice, _descriptor.pixelFormat, bytes, bytesPerRow, bytesPerImage);
};

void Indium::ConcreteTexture::uploadRegion(Indium::Region region, size_t mipmapLevel, size_t slice, PixelFormat accessFormat, const void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	if (_storageMode != StorageMode::Managed && _storageMode != StorageMode::Shared) {
		throw std::runtime_error("Invalid usage of replaceRegion on non-managed and non-shared texture");
	}
	if (_descriptor.sampleCount > 1) {
		throw std::runtime_error("Invalid usage of replaceRegion on a multisample texture");
	}

	if (_backingBuffer) {
		// the rows of the texture are the buffer's, so this is a host write to the buffer (a shadow image is
		// refreshed from it before the next encoder that uses it)
		size_t bytesPerPixel = pixelFormatToByteCount(_descriptor.pixelFormat);
		if (mipmapLevel != 0 || slice != 0 || region.origin.x + region.size.width > _descriptor.width || region.origin.y + region.size.height > _descriptor.height) {
			throw std::runtime_error("Invalid region for replaceRegion");
		}
		auto* destination = static_cast<uint8_t*>(_backingBuffer->contents()) + _backingOffset;
		for (size_t row = 0; row < region.size.height; ++row) {
			std::memcpy(destination + (region.origin.y + row) * _backingBytesPerRow + region.origin.x * bytesPerPixel,
				static_cast<const uint8_t*>(bytes) + row * bytesPerRow, region.size.width * bytesPerPixel);
		}
		return;
	}

	if (pixelFormatIsExtendedRange(_descriptor.pixelFormat)) {
		uploadExtendedRange(region, mipmapLevel, slice, bytes, bytesPerRow, bytesPerImage);
		if (_imported) {
			_device->textureUploader().flushAndWait();
		}
		return;
	}

	// The memory of the image cannot be written by the host when it is optimally tiled, and Metal's replaceRegion
	// has finished when it returns. So the bytes are copied into staging memory now, and the copy into the image is
	// submitted with the next work (see TextureUploader).
	auto aspect = pixelFormatToVkImageAspectFlags(accessFormat);
	auto block = pixelFormatTexelBlock(accessFormat);
	size_t depth = std::max<size_t>(region.size.depth, 1);

	VkBufferImageCopy copyInfo {};
	copyInfo.imageSubresource.aspectMask = aspect;
	copyInfo.imageSubresource.mipLevel = mipmapLevel;
	copyInfo.imageSubresource.baseArrayLayer = slice;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageOffset.x = region.origin.x;
	copyInfo.imageOffset.y = region.origin.y;
	copyInfo.imageOffset.z = region.origin.z;
	copyInfo.imageExtent.width = region.size.width;
	copyInfo.imageExtent.height = region.size.height;
	copyInfo.imageExtent.depth = region.size.depth;

	std::function<void(uint8_t*)> fill;
	size_t byteSize;
	if (block.bytes != 0) {
		// stage the rows tightly packed, and only the bytes the region covers
		size_t rowBytes = (region.size.width + block.width - 1) / block.width * block.bytes;
		size_t rows = (region.size.height + block.height - 1) / block.height;
		if (bytesPerRow < rowBytes && rows > 1) {
			throw std::runtime_error("Invalid bytesPerRow for replaceRegion: shorter than a row of the region");
		}
		size_t imageStride = bytesPerImage != 0 ? bytesPerImage : rows * bytesPerRow;
		byteSize = rowBytes * rows * depth;
		fill = [=](uint8_t* destination) {
			for (size_t image = 0; image < depth; ++image) {
				const auto* source = static_cast<const uint8_t*>(bytes) + image * imageStride;
				if (bytesPerRow == rowBytes) {
					std::memcpy(destination, source, rowBytes * rows);
					destination += rowBytes * rows;
					continue;
				}
				for (size_t row = 0; row < rows; ++row) {
					std::memcpy(destination, source + row * bytesPerRow, rowBytes);
					destination += rowBytes;
				}
			}
		};
	} else {
		// no known texel size (depth and stencil formats): the bytes are taken as they are
		// PVRTC and other formats with no known block size are not handled
		byteSize = bytesPerImage == 0 ? (region.size.height * bytesPerRow) : (depth * bytesPerImage);
		fill = [=](uint8_t* destination) {
			std::memcpy(destination, bytes, byteSize);
		};
	}

	_device->textureUploader().stage(shared_from_this(), byteSize, copyInfo, fill);
	if (_imported) {
		// The buffer is also read by the CPU and by other processes, which see its memory and not the work this
		// device has yet to do: Metal's replaceRegion on such a texture is a CPU write that is in the memory when it
		// returns, and a later write by another user must not be overwritten by this one arriving late.
		_device->textureUploader().flushAndWait();
	}
};

// The bytes of an extended-range texture are codes (see extended-range.private.hpp), which the image does not
// hold: it holds the shader values they stand for. The copy to the image is staged in floats, four per texel
// and tightly packed, converted from the bytes now like any other replaceRegion has its bytes copied now.
void Indium::ConcreteTexture::uploadExtendedRange(Indium::Region region, size_t mipmapLevel, size_t slice, const void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	const PixelFormat format = _descriptor.pixelFormat;
	const size_t texelBytes = ExtendedRange::bytesPerTexel(format);
	const size_t width = region.size.width;
	const size_t height = region.size.height;
	const size_t depth = std::max<size_t>(region.size.depth, 1);
	if (width == 0 || height == 0) {
		return;
	}
	const size_t rowBytes = width * texelBytes;
	if (bytesPerRow < rowBytes && height > 1) {
		throw std::runtime_error("Invalid bytesPerRow for replaceRegion: shorter than a row of the region");
	}
	const size_t imageStride = bytesPerImage != 0 ? bytesPerImage : height * bytesPerRow;

	VkBufferImageCopy copyInfo {};
	copyInfo.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copyInfo.imageSubresource.mipLevel = mipmapLevel;
	copyInfo.imageSubresource.baseArrayLayer = slice;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageOffset.x = region.origin.x;
	copyInfo.imageOffset.y = region.origin.y;
	copyInfo.imageOffset.z = region.origin.z;
	copyInfo.imageExtent.width = width;
	copyInfo.imageExtent.height = height;
	copyInfo.imageExtent.depth = region.size.depth;

	_device->textureUploader().stage(shared_from_this(), width * height * depth * 4 * sizeof(float), copyInfo, [=](uint8_t* destination) {
		for (size_t image = 0; image < depth; ++image) {
			for (size_t row = 0; row < height; ++row) {
				const auto* source = static_cast<const uint8_t*>(bytes) + image * imageStride + row * bytesPerRow;
				for (size_t column = 0; column < width; ++column) {
					float texel[4];
					ExtendedRange::unpackTexel(format, source + column * texelBytes, texel);
					std::memcpy(destination, texel, sizeof(texel));
					destination += sizeof(texel);
				}
			}
		}
	});
};

void Indium::ConcreteTexture::getBytes(Indium::Region region, size_t mipmapLevel, void* bytes, size_t bytesPerRow) {
	return getBytes(region, mipmapLevel, 0, bytes, bytesPerRow, 0);
};

void Indium::ConcreteTexture::getBytes(Indium::Region region, size_t mipmapLevel, size_t slice, void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	downloadRegion(region, mipmapLevel, slice, _descriptor.pixelFormat, bytes, bytesPerRow, bytesPerImage);
};

void Indium::ConcreteTexture::downloadRegion(Indium::Region region, size_t mipmapLevel, size_t slice, PixelFormat accessFormat, void* bytes, size_t bytesPerRow, size_t bytesPerImage) {
	if (_storageMode != StorageMode::Managed && _storageMode != StorageMode::Shared) {
		throw std::runtime_error("Invalid usage of getBytes on non-managed and non-shared texture");
	}
	if (_descriptor.sampleCount > 1) {
		// the samples are read as depth floats; a stencil view of the texture would need its own pass
		if (accessFormat != PixelFormat::Depth32Float && accessFormat != PixelFormat::Depth32Float_Stencil8) {
			throw std::runtime_error("Invalid usage of getBytes on a view of a multisample texture in a format with no known texel size");
		}
		downloadMultisample(region, mipmapLevel, slice, bytes, bytesPerRow);
		return;
	}

	// The unit of a buffer row: one texel, or for a block-compressed format one block, whose rows are
	// bytesPerRow apart (a "row" of a compressed format is a row of blocks, as in replaceRegion).
	auto block = pixelFormatTexelBlock(accessFormat);
	// QUIRK: getBytes on a texture of a single-aspect depth format (Depth32Float, Depth16Unorm) in managed or shared
	// storage reads the depth values instead of failing. The Metal documentation lists the formats getBytes cannot
	// read only by their storage mode, and does not say that a depth texture is refused. Evidence (tier 5, inference):
	// Apple's Chess sample (the Metal renderer of Chess 3.18) reads the depth under the mouse with getBytes on the
	// depth texture of its MTKView, which is shared, to find the square that was clicked, and works on macOS. Not
	// observed on a Mac (no Metal device was available).
	// QUIRK: getBytes on a Depth32Float_Stencil8 texture writes the depth floats only, 4 bytes a pixel, with no stencil
	// byte, instead of failing. Evidence (tier 2, black-box probe P11 on macOS 26.1, Apple M1 Pro): a 2x1 read of a
	// single-sample texture cleared to 0.25 writes two floats of 0.25 at bytesPerRow 8 and 16. The stencil is read on a
	// Mac through an X32_Stencil8 view, which is not handled here.
	// Test: depth-get-bytes in indium's tests
	const size_t depthTexelBytes = accessFormat == PixelFormat::Depth32Float || accessFormat == PixelFormat::Depth32Float_Stencil8 ? 4 : accessFormat == PixelFormat::Depth16Unorm ? 2 : 0;
	if (block.bytes == 0 && depthTexelBytes != 0) {
		block = { 1, 1, depthTexelBytes };
	}
	size_t bytesPerPixel = block.bytes;
	if (bytesPerPixel == 0) {
		throw std::runtime_error("Invalid usage of getBytes on a format with no known texel size");
	}

	// VkBufferImageCopy expresses the buffer's row stride in texels, so a
	// bytesPerRow that is not a whole number of texels (blocks) cannot be honoured here.
	// Rounding it down would hand back a buffer laid out at a different stride
	// than the caller asked for, so refuse it instead.
	if (bytesPerRow % bytesPerPixel != 0) {
		throw std::runtime_error("Invalid bytesPerRow for getBytes: not a whole number of texels");
	}

	if (bytesPerImage != 0 && bytesPerImage % bytesPerRow != 0) {
		throw std::runtime_error("Invalid bytesPerImage for getBytes: not a whole number of rows");
	}

	// a block-compressed image is copied in whole blocks, from a block-aligned origin
	if (region.origin.x % block.width != 0 || region.origin.y % block.height != 0) {
		throw std::runtime_error("Invalid region for getBytes: the origin is not a multiple of the block size");
	}

	if (_backingBuffer) {
		// a host read of the buffer's rows (see uploadRegion)
		if (mipmapLevel != 0 || slice != 0 || region.origin.x + region.size.width > _descriptor.width || region.origin.y + region.size.height > _descriptor.height) {
			throw std::runtime_error("Invalid region for getBytes");
		}
		auto* source = static_cast<const uint8_t*>(_backingBuffer->contents()) + _backingOffset;
		for (size_t row = 0; row < region.size.height; ++row) {
			std::memcpy(static_cast<uint8_t*>(bytes) + row * bytesPerRow,
				source + (region.origin.y + row) * _backingBytesPerRow + region.origin.x * bytesPerPixel, region.size.width * bytesPerPixel);
		}
		return;
	}

	// The read direction of replaceRegion: the image goes the other way, into a temporary host-visible buffer we
	// then read the answer out of. The writes of earlier replaceRegion calls are submitted first, ahead of the
	// copy on the same queue.
	auto aspect = pixelFormatToVkImageAspectFlags(accessFormat);

	size_t rows = (region.size.height + block.height - 1) / block.height;
	auto byteSize = bytesPerImage == 0 ? (rows * bytesPerRow) : (region.size.depth * bytesPerImage);
	// An extended-range image holds shader values, four floats a texel, which are converted to the codes of the
	// caller's bytes once they are read.
	const bool extendedRange = pixelFormatIsExtendedRange(_descriptor.pixelFormat);
	const size_t imageDepth = std::max<size_t>(region.size.depth, 1);
	const size_t floatBytes = extendedRange ? region.size.width * region.size.height * imageDepth * 4 * sizeof(float) : 0;
	auto tmpBuf = std::dynamic_pointer_cast<PrivateBuffer>(_device->newBuffer(extendedRange ? std::max<size_t>(floatBytes, 1) : byteSize, ResourceOptions::StorageModeShared));

	_device->textureUploader().flush();

	// the one-shot command pool is shared by every thread that uploads or reads back
	std::unique_lock oneshotLock(_device->oneshotCommandPoolMutex());
	VkCommandBufferAllocateInfo cmdBufAllocInfo {};
	cmdBufAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmdBufAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmdBufAllocInfo.commandPool = _device->oneshotCommandPool();
	cmdBufAllocInfo.commandBufferCount = 1;

	VkCommandBuffer cmdBuf;
	if (DynamicVK::vkAllocateCommandBuffers(_device->device(), &cmdBufAllocInfo, &cmdBuf) != VK_SUCCESS) {
		// TODO
		abort();
	}

	VkCommandBufferBeginInfo cmdBufBeginInfo {};
	cmdBufBeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	cmdBufBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

	DynamicVK::vkBeginCommandBuffer(cmdBuf, &cmdBufBeginInfo);

	// first, transition the image to the optimal layout for transfer sources; what the GPU wrote earlier
	// (and the uploads submitted just now) has to be visible to the copy
	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = _image;
	barrier.subresourceRange.aspectMask = aspect;
	barrier.subresourceRange.baseMipLevel = mipmapLevel;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.baseArrayLayer = slice;
	barrier.subresourceRange.layerCount = 1;

	DynamicVK::vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	// now encode the copy
	VkBufferImageCopy copyInfo {};
	copyInfo.bufferOffset = 0;
	auto pitch = extendedRange ? BufferTexelPitch { 0, 0 } : bufferTexelPitch(accessFormat, bytesPerRow, bytesPerImage);
	if (depthTexelBytes != 0 && bytesPerRow != 0) {
		pitch = { static_cast<uint32_t>(bytesPerRow / depthTexelBytes), static_cast<uint32_t>(bytesPerImage / bytesPerRow) };
	}
	copyInfo.bufferRowLength = pitch.rowLength;
	copyInfo.bufferImageHeight = pitch.imageHeight;
	// a copy names one aspect: the depth of a combined format (the layout change above names both)
	copyInfo.imageSubresource.aspectMask = accessFormat == PixelFormat::Depth32Float_Stencil8 ? VK_IMAGE_ASPECT_DEPTH_BIT : aspect;
	copyInfo.imageSubresource.mipLevel = mipmapLevel;
	copyInfo.imageSubresource.baseArrayLayer = slice;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageOffset.x = region.origin.x;
	copyInfo.imageOffset.y = region.origin.y;
	copyInfo.imageOffset.z = region.origin.z;
	copyInfo.imageExtent.width = region.size.width;
	copyInfo.imageExtent.height = region.size.height;
	copyInfo.imageExtent.depth = region.size.depth;
	DynamicVK::vkCmdCopyImageToBuffer(cmdBuf, _image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tmpBuf->buffer(), 1, &copyInfo);

	// finally, transition the image back to the general layout, and make the copy visible to the host
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	DynamicVK::vkEndCommandBuffer(cmdBuf);

	// the copy comes after the work already submitted on the queue, which may take longer than a second
	if (!submitAndWait(*_device, cmdBuf)) {
		// the texture's contents are gone; the caller gets zeros rather than what the staging memory held
		std::memset(tmpBuf->contents(), 0, tmpBuf->length());
	}

	DynamicVK::vkFreeCommandBuffers(_device->device(), _device->oneshotCommandPool(), 1, &cmdBuf);
	oneshotLock.unlock();

	if (extendedRange) {
		const size_t imageStride = bytesPerImage != 0 ? bytesPerImage : region.size.height * bytesPerRow;
		const auto* floats = static_cast<const uint8_t*>(tmpBuf->contents());
		for (size_t image = 0; image < imageDepth; ++image) {
			for (size_t row = 0; row < region.size.height; ++row) {
				auto* destination = static_cast<uint8_t*>(bytes) + image * imageStride + row * bytesPerRow;
				for (size_t column = 0; column < region.size.width; ++column) {
					float texel[4];
					std::memcpy(texel, floats, sizeof(texel));
					floats += sizeof(texel);
					ExtendedRange::packTexel(_descriptor.pixelFormat, texel, destination + column * bytesPerPixel);
				}
			}
		}
		return;
	}

	// Only the bytes of the rows are written: what lies between the end of a row and the start of the next one (and
	// after the last row) belongs to the caller, and its buffer may end with the last row.
	const size_t rowBytes = (region.size.width + block.width - 1) / block.width * block.bytes;
	const size_t imageStride = bytesPerImage != 0 ? bytesPerImage : rows * bytesPerRow;
	const auto* tmpBytes = static_cast<const uint8_t*>(tmpBuf->contents());
	// the staging buffer holds as many images as the caller's image stride says (one without it)
	const size_t images = bytesPerImage != 0 ? imageDepth : 1;
	for (size_t image = 0; image < images; ++image) {
		if (rowBytes == bytesPerRow) {
			std::memcpy(static_cast<uint8_t*>(bytes) + image * imageStride, tmpBytes + image * imageStride, rowBytes * rows);
			continue;
		}
		for (size_t row = 0; row < rows; ++row) {
			std::memcpy(static_cast<uint8_t*>(bytes) + image * imageStride + row * bytesPerRow, tmpBytes + image * imageStride + row * bytesPerRow, rowBytes);
		}
	}
};

// QUIRK: getBytes on a shared or managed multisample Depth32Float or Depth32Float_Stencil8 texture writes every sample of every pixel of the region, the
// samples of a pixel adjacent (pixel 0 sample 0..n-1, pixel 1 sample 0..n-1, ...), and moves to the next row of the caller's
// bytes by bytesPerRow. A bytesPerRow of width * 4 * sampleCount gives the samples with no gap; a smaller one makes the rows
// overlap, so the next row overwrites the end of the last one. The samples are not resolved: the pixels a primitive covers in
// part have mixed values. Evidence (tier 2, black-box probe P8 on macOS 26.1, Apple M1 Pro, Depth32Float, four samples, 4x4):
// a full-screen triangle at depth 0.25 over a clear of 1.0 reads back 0.25 in all 64 floats with bytesPerRow 64, and a diagonal
// triangle reads "1 1 0.25 0.25 | 1 1 1 1 ..." in the first row; with bytesPerRow 16 every row holds the four samples of the
// first pixel of its row. Neither raises. Probe P11 (same Mac) on Depth32Float_Stencil8, 4 samples, region 2x1: 8 floats of
// depth, 4 bytes a sample and no stencil byte, the same as Depth32Float. Stencil is not read: a Mac reads it through an
// X32_Stencil8 view (one byte a sample), which is not handled here.
// Test: depth-get-bytes in indium's tests
void Indium::ConcreteTexture::downloadMultisample(Indium::Region region, size_t mipmapLevel, size_t slice, void* bytes, size_t bytesPerRow) {
	if (mipmapLevel != 0 || slice != 0 || region.origin.z != 0 || region.size.depth > 1
		|| region.origin.x + region.size.width > _descriptor.width || region.origin.y + region.size.height > _descriptor.height) {
		throw std::runtime_error("Invalid region for getBytes on a multisample texture");
	}
	const size_t width = region.size.width;
	const size_t height = region.size.height;
	if (width == 0 || height == 0) {
		return;
	}
	const size_t samples = _descriptor.sampleCount;
	const size_t rowBytes = width * samples * sizeof(float);
	auto tmpBuf = std::dynamic_pointer_cast<PrivateBuffer>(_device->newBuffer(rowBytes * height, ResourceOptions::StorageModeShared));
	if (!tmpBuf) {
		throw std::runtime_error("Cannot allocate the staging buffer to read a multisample texture");
	}

	_device->textureUploader().flush();

	// made for each read: getBytes on a multisample texture is rare (the depth under the mouse), and the device's
	// pipeline cache makes the pipeline cheap to make again
	MultisampleReadbackKernel kernel(*_device);
	VkDevice device = _device->device();

	VkDescriptorPoolSize poolSizes[2] {};
	poolSizes[0].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	poolSizes[0].descriptorCount = 1;
	poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	poolSizes[1].descriptorCount = 1;
	VkDescriptorPoolCreateInfo poolInfo {};
	poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	poolInfo.maxSets = 1;
	poolInfo.poolSizeCount = 2;
	poolInfo.pPoolSizes = poolSizes;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	if (DynamicVK::vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool) != VK_SUCCESS) {
		throw std::runtime_error("Cannot create a descriptor pool to read a multisample texture");
	}
	VkDescriptorSetLayout setLayout = kernel.setLayout();
	VkDescriptorSetAllocateInfo setInfo {};
	setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	setInfo.descriptorPool = pool;
	setInfo.descriptorSetCount = 1;
	setInfo.pSetLayouts = &setLayout;
	VkDescriptorSet set = VK_NULL_HANDLE;
	if (DynamicVK::vkAllocateDescriptorSets(device, &setInfo, &set) != VK_SUCCESS) {
		DynamicVK::vkDestroyDescriptorPool(device, pool, nullptr);
		throw std::runtime_error("Cannot allocate a descriptor set to read a multisample texture");
	}

	// the one-shot command pool is shared by every thread that uploads or reads back
	std::unique_lock oneshotLock(_device->oneshotCommandPoolMutex());
	VkCommandBufferAllocateInfo cmdBufAllocInfo {};
	cmdBufAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmdBufAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmdBufAllocInfo.commandPool = _device->oneshotCommandPool();
	cmdBufAllocInfo.commandBufferCount = 1;
	VkCommandBuffer cmdBuf;
	if (DynamicVK::vkAllocateCommandBuffers(device, &cmdBufAllocInfo, &cmdBuf) != VK_SUCCESS) {
		abort();
	}

	VkCommandBufferBeginInfo cmdBufBeginInfo {};
	cmdBufBeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	cmdBufBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	DynamicVK::vkBeginCommandBuffer(cmdBuf, &cmdBufBeginInfo);

	// what the GPU wrote to the image earlier is visible to the pass; the image stays in the general layout
	VkMemoryBarrier toShader {};
	toShader.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	toShader.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	DynamicVK::vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &toShader, 0, nullptr, 0, nullptr);

	kernel.record(cmdBuf, set, sampledImageView(), tmpBuf->buffer(), tmpBuf->bufferOffset(),
		static_cast<uint32_t>(region.origin.x), static_cast<uint32_t>(region.origin.y), static_cast<uint32_t>(width), static_cast<uint32_t>(height),
		static_cast<uint32_t>(samples));

	VkMemoryBarrier toHost {};
	toHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	toHost.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	DynamicVK::vkCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
	DynamicVK::vkEndCommandBuffer(cmdBuf);

	// the pass comes after the work already submitted on the queue, which may take longer than a second
	if (!submitAndWait(*_device, cmdBuf)) {
		std::memset(tmpBuf->contents(), 0, tmpBuf->length());
	}
	DynamicVK::vkFreeCommandBuffers(device, _device->oneshotCommandPool(), 1, &cmdBuf);
	oneshotLock.unlock();
	DynamicVK::vkDestroyDescriptorPool(device, pool, nullptr);

	const auto* tmpBytes = static_cast<const uint8_t*>(tmpBuf->contents());
	for (size_t row = 0; row < height; ++row) {
		std::memcpy(static_cast<uint8_t*>(bytes) + row * bytesPerRow, tmpBytes + row * rowBytes, rowBytes);
	}
};

std::shared_ptr<Indium::Heap> Indium::ConcreteTexture::heap() {
	return _heapAllocation ? _heapAllocation->heap() : nullptr;
};

size_t Indium::ConcreteTexture::heapOffset() {
	// only a placement heap's resources have an offset the caller chose
	if (_heapAllocation && _heapAllocation->heap()->type() == HeapType::Placement) {
		return _heapAllocation->offset();
	}
	return 0;
};

size_t Indium::ConcreteTexture::allocatedSize() {
	return _requiredSize;
};

void Indium::ConcreteTexture::makeAliasable() {
	if (_heapAllocation) {
		_heapAllocation->makeAliasable();
	}
};

bool Indium::ConcreteTexture::isAliasable() {
	return _heapAllocation && _heapAllocation->isAliasable();
};

std::shared_ptr<Indium::Heap> Indium::TextureView::heap() {
	return _original->heap();
};

size_t Indium::TextureView::heapOffset() {
	return _original->heapOffset();
};

size_t Indium::TextureView::allocatedSize() {
	return _original->allocatedSize();
};

void Indium::TextureView::makeAliasable() {
	_original->makeAliasable();
};

bool Indium::TextureView::isAliasable() {
	return _original->isAliasable();
};


Indium::BufferTexture::BufferTexture(std::shared_ptr<PrivateDevice> device, const TextureDescriptor& descriptor, std::shared_ptr<PrivateBuffer> buffer, size_t offset):
	PrivateTexture(device),
	_descriptor(descriptor),
	_buffer(std::move(buffer)),
	_offset(offset)
{
	auto format = pixelFormatToVkFormat(_descriptor.pixelFormat);
	size_t texelSize = pixelFormatToByteCount(_descriptor.pixelFormat);
	if (format == VK_FORMAT_UNDEFINED || texelSize == 0 || _descriptor.width == 0) {
		throw std::runtime_error("A texture buffer needs an uncompressed color pixel format and at least one texel");
	}
	// the texels have to lie inside the buffer; the products are checked so a huge width cannot wrap
	if (_offset > _buffer->length() || _descriptor.width > (_buffer->length() - _offset) / texelSize) {
		throw std::runtime_error("The buffer is too small for the texture buffer");
	}

	VkFormatProperties formatProperties {};
	DynamicVK::vkGetPhysicalDeviceFormatProperties(_device->physicalDevice(), format, &formatProperties);
	bool atomic = (_descriptor.usage & TextureUsage::ShaderAtomic) != TextureUsage::Unknown;
	if (atomic && (!(formatProperties.bufferFeatures & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT)
		|| (descriptor.pixelFormat != PixelFormat::R32Uint && descriptor.pixelFormat != PixelFormat::R32Sint))) {
		throw std::runtime_error("The texture buffer format does not support VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT for Metal");
	}
	bool write = atomic || (_descriptor.usage & TextureUsage::ShaderWrite) != TextureUsage::Unknown;
	VkFormatFeatureFlags required = write ? VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT : VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
	if ((_descriptor.usage & TextureUsage::ShaderRead) != TextureUsage::Unknown && write) {
		required |= VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
	}
	if ((formatProperties.bufferFeatures & required) != required) {
		throw std::runtime_error("The device cannot make a texel buffer with this pixel format and usage");
	}

	VkBufferViewCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
	info.buffer = _buffer->buffer();
	info.format = format;
	info.offset = _buffer->bufferOffset() + _offset;
	info.range = _descriptor.width * texelSize;
	if (DynamicVK::vkCreateBufferView(_device->device(), &info, nullptr, &_view) != VK_SUCCESS) {
		throw std::runtime_error("Failed to create a buffer view");
	}
};

Indium::BufferTexture::~BufferTexture() {
	if (_view != VK_NULL_HANDLE) {
		DynamicVK::vkDestroyBufferView(_device->device(), _view, nullptr);
	}
};

Indium::TextureType Indium::BufferTexture::textureType() const {
	return TextureType::eTextureBuffer;
};

Indium::PixelFormat Indium::BufferTexture::pixelFormat() const {
	return _descriptor.pixelFormat;
};

size_t Indium::BufferTexture::width() const {
	return _descriptor.width;
};

size_t Indium::BufferTexture::height() const {
	return 1;
};

size_t Indium::BufferTexture::depth() const {
	return 1;
};

size_t Indium::BufferTexture::mipmapLevelCount() const {
	return 1;
};

size_t Indium::BufferTexture::arrayLength() const {
	return 1;
};

size_t Indium::BufferTexture::sampleCount() const {
	return 1;
};

bool Indium::BufferTexture::framebufferOnly() const {
	return false;
};

Indium::TextureUsage Indium::BufferTexture::usage() const {
	return _descriptor.usage;
};

bool Indium::BufferTexture::allowGPUOptimizedContents() const {
	return false;
};

bool Indium::BufferTexture::shareable() const {
	return false;
};

Indium::TextureSwizzleChannels Indium::BufferTexture::swizzle() const {
	return _descriptor.swizzle;
};

VkImageView Indium::BufferTexture::imageView() {
	return VK_NULL_HANDLE;
};

VkImage Indium::BufferTexture::image() {
	return VK_NULL_HANDLE;
};

VkImageLayout Indium::BufferTexture::imageLayout() {
	return VK_IMAGE_LAYOUT_UNDEFINED;
};

VkBufferView Indium::BufferTexture::bufferView() {
	return _view;
};

Indium::HazardRange Indium::BufferTexture::hazardRange() {
	return _buffer->hazardRange(_offset, _descriptor.width * pixelFormatToByteCount(_descriptor.pixelFormat));
};

Indium::HazardTrackingMode Indium::BufferTexture::hazardTrackingMode() const {
	return _buffer->hazardTrackingMode();
};

bool Indium::BufferTexture::mayBeWrittenByShader() {
	return (_descriptor.usage & TextureUsage::ShaderWrite) != TextureUsage::Unknown;
};

std::shared_ptr<Indium::Buffer> Indium::BufferTexture::buffer() const {
	return _buffer;
};

size_t Indium::BufferTexture::bufferOffset() const {
	return _offset;
};

size_t Indium::BufferTexture::bufferBytesPerRow() const {
	return _descriptor.width * pixelFormatToByteCount(_descriptor.pixelFormat);
};

std::shared_ptr<Indium::Texture> Indium::BufferTexture::newTextureView(PixelFormat, TextureType, const Range<size_t>&, const Range<size_t>&) {
	return nullptr;
};

std::shared_ptr<Indium::Texture> Indium::BufferTexture::newTextureView(PixelFormat, TextureType, const Range<size_t>&, const Range<size_t>&, const TextureSwizzleChannels&) {
	return nullptr;
};

void Indium::BufferTexture::replaceRegion(Indium::Region, size_t, const void*, size_t) {
	throw std::runtime_error("The texels of a texture buffer are the buffer's contents; write them through the buffer");
};

void Indium::BufferTexture::replaceRegion(Indium::Region, size_t, size_t, const void*, size_t, size_t) {
	throw std::runtime_error("The texels of a texture buffer are the buffer's contents; write them through the buffer");
};
