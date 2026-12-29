// Copyright (C) 2026 Lubos Dolezel
#include <indium/tile-render-pipeline.private.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/library.private.hpp>
#include <indium/shader-capabilities.private.hpp>
#include <indium/tile-attachment-copy.private.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace {
	enum class NumericKind { Float, Signed, Unsigned };

	NumericKind typeKind(const std::string& type) {
		if (type.rfind("uint", 0) == 0) return NumericKind::Unsigned;
		if (type.rfind("int", 0) == 0) return NumericKind::Signed;
		return NumericKind::Float;
	}

	NumericKind formatKind(Indium::PixelFormat format) {
		using Indium::PixelFormat;
		switch (format) {
			case PixelFormat::R8Uint: case PixelFormat::R16Uint: case PixelFormat::R32Uint:
			case PixelFormat::RG8Uint: case PixelFormat::RG16Uint: case PixelFormat::RG32Uint:
			case PixelFormat::RGBA8Uint: case PixelFormat::RGBA16Uint: case PixelFormat::RGBA32Uint:
			case PixelFormat::RGB10A2Uint: return NumericKind::Unsigned;
			case PixelFormat::R8Sint: case PixelFormat::R16Sint: case PixelFormat::R32Sint:
			case PixelFormat::RG8Sint: case PixelFormat::RG16Sint: case PixelFormat::RG32Sint:
			case PixelFormat::RGBA8Sint: case PixelFormat::RGBA16Sint: case PixelFormat::RGBA32Sint:
				return NumericKind::Signed;
			default:
				return NumericKind::Float;
		}
	}

}

Indium::PrivateTileRenderPipelineState::PrivateTileRenderPipelineState(std::shared_ptr<PrivateDevice> device, const TileRenderPipelineDescriptor& descriptor):
	_privateDevice(device), _colorAttachments(descriptor.colorAttachments)
{
	if (!descriptor.tileFunction) {
		throw std::invalid_argument("A tile render pipeline requires a tile function");
	}
	const auto function = std::dynamic_pointer_cast<PrivateFunction>(descriptor.tileFunction);
	const auto& info = function->functionInfo();
	if (info.fragmentImageblock) {
		throw std::invalid_argument("Fragment functions with imageblock_data require ordered fragment imageblock access, which is not supported");
	}
	if (descriptor.tileFunction->functionType() != FunctionType::Kernel || !info.implicitImageblock) {
		throw std::invalid_argument("The tile function is not an implicit-imageblock kernel");
	}
	if (descriptor.rasterSampleCount != 1) {
		VkPhysicalDeviceFeatures2 features {};
		features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_privateDevice->physicalDevice(), &features);
		if (!features.features.shaderStorageImageMultisample) {
			throw std::invalid_argument("Per-sample tile imageblocks require shaderStorageImageMultisample");
		}
		throw std::invalid_argument("Per-sample tile imageblocks are not implemented");
	}
	const auto& capabilities = function->library()->capabilities(function->name());
	if (capabilities.count(SpirvCapability::StorageImageReadWithoutFormat)) {
		_storageRequirements |= VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT;
	}
	if (capabilities.count(SpirvCapability::StorageImageWriteWithoutFormat)) {
		_storageRequirements |= VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
	}
	for (const auto& attachment: info.tileAttachments) {
		if (attachment.attachment >= _colorAttachments.size() || _colorAttachments[attachment.attachment] == PixelFormat::Invalid) {
			throw std::invalid_argument("Tile function attachment " + std::to_string(attachment.attachment) + " is not present in the pipeline descriptor");
		}
		if (typeKind(attachment.typeName) != formatKind(_colorAttachments[attachment.attachment])) {
			throw std::invalid_argument("Tile imageblock member " + attachment.name + " does not fit attachment " + std::to_string(attachment.attachment) + "'s pixel format");
		}
		auto format = _privateDevice->textureVkFormat(_colorAttachments[attachment.attachment]);
		if (auto sibling = unormSiblingOfSrgb(format); sibling != VK_FORMAT_UNDEFINED) format = sibling;
		VkFormatProperties3 properties3 {};
		properties3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
		VkFormatProperties2 properties {};
		properties.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
		properties.pNext = &properties3;
		DynamicVK::vkGetPhysicalDeviceFormatProperties2(_privateDevice->physicalDevice(), format, &properties);
		if (auto feature = missingTileStorageFeature(_storageRequirements & ~properties3.optimalTilingFeatures)) {
			throw std::invalid_argument("Tile attachment " + std::to_string(attachment.attachment) + " requires " + feature);
		}
		if (attachment.offset > std::numeric_limits<size_t>::max() - attachment.size) {
			throw std::invalid_argument("Tile imageblock layout overflows size_t");
		}
		_sampleLength = std::max(_sampleLength, attachment.offset + attachment.size);
	}
	ComputePipelineDescriptor compute;
	compute.computeFunction = descriptor.tileFunction;
	compute.buffers = descriptor.tileBuffers;
	compute.maxTotalThreadsPerThreadgroup = descriptor.maxTotalThreadsPerThreadgroup;
	compute.requiredThreadsPerThreadgroup = descriptor.requiredThreadsPerThreadgroup;
	_computePipeline = std::make_shared<PrivateComputePipelineState>(_privateDevice, compute, true);
	_maxTotalThreadsPerThreadgroup = _computePipeline->maxTotalThreadsPerThreadgroup();
	_threadgroupSizeMatchesTileSize = descriptor.threadgroupSizeMatchesTileSize;
	_imageblockSampleLength = _sampleLength;
}

Indium::PrivateTileRenderPipelineState::~PrivateTileRenderPipelineState() = default;

std::shared_ptr<Indium::Device> Indium::PrivateTileRenderPipelineState::device() { return _privateDevice; }
std::shared_ptr<Indium::FunctionHandle> Indium::PrivateTileRenderPipelineState::functionHandle(std::shared_ptr<Function>, RenderStages) { return nullptr; }
std::shared_ptr<Indium::VisibleFunctionTable> Indium::PrivateTileRenderPipelineState::newVisibleFunctionTable(const VisibleFunctionTableDescriptor&, RenderStages) { return nullptr; }

size_t Indium::PrivateTileRenderPipelineState::tileImageblockMemoryLength(Size dimensions) const {
	if (dimensions.width && dimensions.height > std::numeric_limits<size_t>::max() / dimensions.width) {
		throw std::invalid_argument("Tile imageblock dimensions overflow size_t");
	}
	const size_t pixels = dimensions.width * dimensions.height;
	if (_sampleLength && pixels > std::numeric_limits<size_t>::max() / _sampleLength) {
		throw std::invalid_argument("Tile imageblock memory length overflows size_t");
	}
	return pixels * _sampleLength;
}
