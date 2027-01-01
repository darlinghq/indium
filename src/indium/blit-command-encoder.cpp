#include <indium/blit-command-encoder.private.hpp>
#include <indium/counter.private.hpp>
#include <indium/event.private.hpp>
#include <indium/command-encoder.private.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/texture.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <algorithm>
#include <stdexcept>
#include <limits>

namespace {
	// copies, fills and blits are transfer operations
	constexpr VkPipelineStageFlags2 transferStage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;

	bool isTracked(const std::shared_ptr<Indium::Resource>& resource) {
		return resource && resource->hazardTrackingMode() == Indium::HazardTrackingMode::HazardTrackingModeTracked;
	}

	/** The next command reads or writes `length` bytes of the buffer from `offset`. */
	void useBuffer(Indium::PrivateCommandBuffer& commandBuffer, const std::shared_ptr<Indium::PrivateBuffer>& buffer, size_t offset, size_t length, bool write) {
		if (commandBuffer.hazardsTracked() && isTracked(buffer)) {
			commandBuffer.hazards().use(buffer->hazardRange(offset, length), transferStage, write ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_TRANSFER_READ_BIT);
		}
	}

	/** The next command reads or writes the texture (all of it: its subresources are not told apart). */
	void useTexture(Indium::PrivateCommandBuffer& commandBuffer, const std::shared_ptr<Indium::PrivateTexture>& texture, bool write) {
		if (commandBuffer.hazardsTracked() && isTracked(texture)) {
			commandBuffer.hazards().use(texture->hazardRange(), transferStage, write ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_TRANSFER_READ_BIT);
		}
	}

	/** Records what the uses before it need. */
	void flushUses(Indium::PrivateCommandBuffer& commandBuffer) {
		if (commandBuffer.hazardsTracked()) {
			commandBuffer.hazards().flush(commandBuffer.commandBuffer());
		}
	}

	/**
	 * The transition back to the texture's own layout ends with a barrier to every later command (see the callers), which
	 * orders everything that touched the texture before them: nothing is outstanding for it.
	 */
	void releaseTexture(Indium::PrivateCommandBuffer& commandBuffer, const std::shared_ptr<Indium::PrivateTexture>& texture) {
		if (commandBuffer.hazardsTracked() && isTracked(texture)) {
			commandBuffer.hazards().release(texture->hazardRange());
		}
	}
}

Indium::BlitCommandEncoder::~BlitCommandEncoder() {};

Indium::PrivateBlitCommandEncoder::PrivateBlitCommandEncoder(std::shared_ptr<PrivateCommandBuffer> commandBuffer):
	_privateCommandBuffer(commandBuffer),
	_privateDevice(commandBuffer->privateDevice())
	{};

namespace {
	// A texture buffer has no image: its texels are bytes of its buffer, and a copy to or from it is one of those bytes.
	struct TexelBytes {
		std::shared_ptr<Indium::Buffer> buffer;
		size_t offset;
		size_t size;
	};

	// turns a region of a texture buffer into a byte range of its buffer; Example (#bybylang): fn texel_bytes(t, region) { check region in one row of t; (t.buffer, t.offset + x * size, width * size) }
	TexelBytes texelBytes(const Indium::Texture& texture, size_t slice, size_t level, Indium::Origin origin, Indium::Size size) {
		if (slice != 0 || level != 0 || origin.y != 0 || origin.z != 0 || size.height != 1 || size.depth != 1
			|| origin.x > texture.width() || size.width > texture.width() - origin.x) {
			throw std::runtime_error("A copy has a region that is not in its texture buffer");
		}
		size_t texelSize = Indium::pixelFormatToByteCount(texture.pixelFormat());
		return { texture.buffer(), texture.bufferOffset() + origin.x * texelSize, size.width * texelSize };
	}
}

Indium::PrivateBlitCommandEncoder::PrivateBlitCommandEncoder(std::shared_ptr<PrivateCommandBuffer> commandBuffer, const BlitPassDescriptor& descriptor):
	_privateCommandBuffer(commandBuffer),
	_privateDevice(commandBuffer->privateDevice()),
	_descriptor(descriptor)
{
	for (const auto& [index, attachment]: _descriptor.sampleBufferAttachments) {
		PrivateCounterSampleBuffer::record(attachment.sampleBuffer, commandBuffer->commandBuffer(), attachment.startOfEncoderSampleIndex, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
	}
};

Indium::PrivateBlitCommandEncoder::~PrivateBlitCommandEncoder() {
	// nothing for now
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Buffer>& source, size_t sourceOffset, const std::shared_ptr<Buffer>& destination, size_t destinationOffset, size_t size) {
	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateSource = std::dynamic_pointer_cast<PrivateBuffer>(source);
	cmdbuf->retainResource(privateSource);
	auto privateDest = std::dynamic_pointer_cast<PrivateBuffer>(destination);
	cmdbuf->retainResource(privateDest);

	VkBufferCopy info {};

	info.srcOffset = sourceOffset + privateSource->bufferOffset();
	info.dstOffset = destinationOffset + privateDest->bufferOffset();
	info.size = size;

	useBuffer(*cmdbuf, privateSource, sourceOffset, size, false);
	useBuffer(*cmdbuf, privateDest, destinationOffset, size, true);
	flushUses(*cmdbuf);

	DynamicVK::vkCmdCopyBuffer(cmdbuf->commandBuffer(), privateSource->buffer(), privateDest->buffer(), 1, &info);
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Buffer>& source, size_t sourceOffset, size_t sourceBytesPerRow, size_t sourceBytesPerImage, Size sourceSize, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, Origin destinationOrigin, BlitOption options) {
	if (destination->textureType() == TextureType::eTextureBuffer) {
		auto texels = texelBytes(*destination, destinationSlice, destinationLevel, destinationOrigin, sourceSize);
		if (texels.size != 0) {
			copy(source, sourceOffset, texels.buffer, texels.offset, texels.size);
		}
		return;
	}

	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateSource = std::dynamic_pointer_cast<PrivateBuffer>(source);
	cmdbuf->retainResource(privateSource);
	auto privateDest = std::dynamic_pointer_cast<PrivateTexture>(destination);

	// the bytes of an extended-range texture are codes, which its image does not hold (see extended-range.private.hpp)
	if (pixelFormatIsExtendedRange(destination->pixelFormat())) {
		throw std::runtime_error("Copying from a buffer to a texture in an extended-range pixel format is not supported");
	}

	if (std::find(_readWriteTextures.begin(), _readWriteTextures.end(), destination) == _readWriteTextures.end()) {
		_readWriteTextures.push_back(destination);
	}

	if (options != BlitOption::None) {
		throw std::runtime_error("TODO: support blit options");
	}

	auto aspect = pixelFormatToVkImageAspectFlags(privateDest->pixelFormat());
	// the level and slice of the destination's image, which for a view are not the view's own numbers
	destinationLevel += privateDest->imageBaseLevel();
	destinationSlice += privateDest->imageBaseLayer();

	useBuffer(*cmdbuf, privateSource, sourceOffset, SIZE_MAX, false);
	useTexture(*cmdbuf, privateDest, true);
	flushUses(*cmdbuf);

	// first, transition the image to the optimal layout for transfer destinations
	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	// TODO: relax this mask if possible
	barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = privateDest->imageLayout();
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = privateDest->image();
	barrier.subresourceRange.aspectMask = aspect;
	barrier.subresourceRange.baseMipLevel = destinationLevel;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.baseArrayLayer = destinationSlice;
	barrier.subresourceRange.layerCount = 1;

	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	// now encode the copy
	VkBufferImageCopy copyInfo {};
	auto pitch = bufferTexelPitch(privateDest->pixelFormat(), sourceBytesPerRow, sourceBytesPerImage);
	copyInfo.bufferOffset = sourceOffset + privateSource->bufferOffset();
	copyInfo.bufferRowLength = pitch.rowLength;
	copyInfo.bufferImageHeight = pitch.imageHeight;
	copyInfo.imageSubresource.aspectMask = aspect;
	copyInfo.imageSubresource.mipLevel = destinationLevel;
	copyInfo.imageSubresource.baseArrayLayer = destinationSlice;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageOffset.x = destinationOrigin.x;
	copyInfo.imageOffset.y = destinationOrigin.y;
	copyInfo.imageOffset.z = destinationOrigin.z;
	copyInfo.imageExtent.width = sourceSize.width;
	copyInfo.imageExtent.height = sourceSize.height;
	copyInfo.imageExtent.depth = sourceSize.depth;
	DynamicVK::vkCmdCopyBufferToImage(cmdbuf->commandBuffer(), privateSource->buffer(), privateDest->image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyInfo);

	// finally, transition the image back to the original layout
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = privateDest->imageLayout();
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	// TODO: relax this mask if possible
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	releaseTexture(*cmdbuf, privateDest);
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, Origin sourceOrigin, Size sourceSize, const std::shared_ptr<Buffer>& destination, size_t destinationOffset, size_t destinationBytesPerRow, size_t destinationBytesPerImage, BlitOption options) {
	if (source->textureType() == TextureType::eTextureBuffer) {
		auto texels = texelBytes(*source, sourceSlice, sourceLevel, sourceOrigin, sourceSize);
		if (texels.size != 0) {
			copy(texels.buffer, texels.offset, destination, destinationOffset, texels.size);
		}
		return;
	}

	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateSource = std::dynamic_pointer_cast<PrivateTexture>(source);
	auto privateDest = std::dynamic_pointer_cast<PrivateBuffer>(destination);
	cmdbuf->retainResource(privateDest);

	if (pixelFormatIsExtendedRange(source->pixelFormat())) {
		throw std::runtime_error("Copying from a texture in an extended-range pixel format to a buffer is not supported");
	}

	if (std::find(_readOnlyTextures.begin(), _readOnlyTextures.end(), source) == _readOnlyTextures.end()) {
		_readOnlyTextures.push_back(source);
	}

	if (options != BlitOption::None) {
		throw std::runtime_error("TODO: support blit options");
	}

	auto aspect = pixelFormatToVkImageAspectFlags(privateSource->pixelFormat());
	// the level and slice of the source's image, which for a view are not the view's own numbers
	sourceLevel += privateSource->imageBaseLevel();
	sourceSlice += privateSource->imageBaseLayer();

	useTexture(*cmdbuf, privateSource, false);
	useBuffer(*cmdbuf, privateDest, destinationOffset, SIZE_MAX, true);
	flushUses(*cmdbuf);

	// first, transition the image to the optimal layout for transfer sources
	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	// TODO: relax this mask if possible
	barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = privateSource->imageLayout();
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = privateSource->image();
	barrier.subresourceRange.aspectMask = aspect;
	barrier.subresourceRange.baseMipLevel = sourceLevel;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.baseArrayLayer = sourceSlice;
	barrier.subresourceRange.layerCount = 1;

	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	// now encode the copy
	VkBufferImageCopy copyInfo {};
	auto pitch = bufferTexelPitch(privateSource->pixelFormat(), destinationBytesPerRow, destinationBytesPerImage);
	copyInfo.bufferOffset = destinationOffset + privateDest->bufferOffset();
	copyInfo.bufferRowLength = pitch.rowLength;
	copyInfo.bufferImageHeight = pitch.imageHeight;
	copyInfo.imageSubresource.aspectMask = aspect;
	copyInfo.imageSubresource.mipLevel = sourceLevel;
	copyInfo.imageSubresource.baseArrayLayer = sourceSlice;
	copyInfo.imageSubresource.layerCount = 1;
	copyInfo.imageOffset.x = sourceOrigin.x;
	copyInfo.imageOffset.y = sourceOrigin.y;
	copyInfo.imageOffset.z = sourceOrigin.z;
	copyInfo.imageExtent.width = sourceSize.width;
	copyInfo.imageExtent.height = sourceSize.height;
	copyInfo.imageExtent.depth = sourceSize.depth;
	DynamicVK::vkCmdCopyImageToBuffer(cmdbuf->commandBuffer(), privateSource->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, privateDest->buffer(), 1, &copyInfo);

	// finally, transition the image back to the original layout
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = privateSource->imageLayout();
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	// TODO: relax this mask if possible
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	releaseTexture(*cmdbuf, privateSource);
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, Origin sourceOrigin, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, Origin destinationOrigin, size_t sliceCount, size_t levelCount, Size size) {
	// A texture buffer on either side is the buffer of the copy, whose one row it holds.
	if (source->textureType() == TextureType::eTextureBuffer) {
		auto texels = texelBytes(*source, sourceSlice, sourceLevel, sourceOrigin, size);
		if (texels.size != 0) {
			copy(texels.buffer, texels.offset, texels.size, texels.size, size, destination, destinationSlice, destinationLevel, destinationOrigin, BlitOption::None);
		}
		return;
	}
	if (destination->textureType() == TextureType::eTextureBuffer) {
		auto texels = texelBytes(*destination, destinationSlice, destinationLevel, destinationOrigin, size);
		if (texels.size != 0) {
			copy(source, sourceSlice, sourceLevel, sourceOrigin, size, texels.buffer, texels.offset, texels.size, texels.size, BlitOption::None);
		}
		return;
	}

	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateSource = std::dynamic_pointer_cast<PrivateTexture>(source);
	auto privateDest = std::dynamic_pointer_cast<PrivateTexture>(destination);

	if (std::find(_readOnlyTextures.begin(), _readOnlyTextures.end(), source) == _readOnlyTextures.end()) {
		_readOnlyTextures.push_back(source);
	}
	if (std::find(_readWriteTextures.begin(), _readWriteTextures.end(), destination) == _readWriteTextures.end()) {
		_readWriteTextures.push_back(destination);
	}

	auto aspect = pixelFormatToVkImageAspectFlags(privateSource->pixelFormat());
	// the levels and slices of the images, which for a view are not the view's own numbers
	sourceLevel += privateSource->imageBaseLevel();
	sourceSlice += privateSource->imageBaseLayer();
	destinationLevel += privateDest->imageBaseLevel();
	destinationSlice += privateDest->imageBaseLayer();

	// The extent of each level copied. A level is at least one texel in each dimension, and a 2D or array image has a
	// depth of one at every level, whatever depth the size gives. Nothing is copied when the size has no texels: Vulkan
	// allows no empty copy.
	bool volume = privateSource->textureType() == TextureType::e3D;
	auto levelExtent = [&](size_t i) {
		VkExtent3D extent;
		extent.width = static_cast<uint32_t>(std::max<size_t>(1, size.width >> i));
		extent.height = static_cast<uint32_t>(std::max<size_t>(1, size.height >> i));
		extent.depth = volume ? static_cast<uint32_t>(std::max<size_t>(1, size.depth >> i)) : 1;
		return extent;
	};
	if (size.width == 0 || size.height == 0 || (volume && size.depth == 0) || sliceCount == 0 || levelCount == 0) {
		return;
	}

	// A copy of a texture's region onto itself changes nothing, and Vulkan allows no copy whose source and destination
	// overlap.
	bool sameImage = privateSource->image() == privateDest->image();
	if (sameImage && sourceLevel == destinationLevel && sourceSlice == destinationSlice
		&& sourceOrigin.x == destinationOrigin.x && sourceOrigin.y == destinationOrigin.y && sourceOrigin.z == destinationOrigin.z) {
		return;
	}

	useTexture(*cmdbuf, privateSource, false);
	useTexture(*cmdbuf, privateDest, true);
	flushUses(*cmdbuf);

	// first, transition the images to the optimal layouts for transfers (one as the source, the other as the destination).
	// A copy between parts of one image uses the general layout for both: the parts may share levels and slices, which
	// can only be in one layout, and Vulkan requires the general layout where they do.
	VkImageLayout sourceLayout = sameImage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkImageLayout destinationLayout = sameImage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

	VkImageMemoryBarrier barriers[2] = {};

	barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	// TODO: relax this mask if possible
	barriers[0].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barriers[0].oldLayout = privateSource->imageLayout();
	barriers[0].newLayout = sourceLayout;
	barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].image = privateSource->image();
	barriers[0].subresourceRange.aspectMask = aspect;
	barriers[0].subresourceRange.baseMipLevel = sourceLevel;
	barriers[0].subresourceRange.levelCount = levelCount;
	barriers[0].subresourceRange.baseArrayLayer = sourceSlice;
	barriers[0].subresourceRange.layerCount = sliceCount;

	barriers[1] = barriers[0];
	barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barriers[1].oldLayout = privateDest->imageLayout();
	barriers[1].newLayout = destinationLayout;
	barriers[1].image = privateDest->image();
	// the levels and slices the copy writes, which need not be those it reads
	barriers[1].subresourceRange.baseMipLevel = destinationLevel;
	barriers[1].subresourceRange.baseArrayLayer = destinationSlice;

	// one image is transitioned once, over the levels and slices both parts span
	uint32_t barrierCount = 2;
	if (sameImage) {
		auto lowLevel = std::min(sourceLevel, destinationLevel), lowSlice = std::min(sourceSlice, destinationSlice);
		barriers[0].subresourceRange.baseMipLevel = lowLevel;
		barriers[0].subresourceRange.levelCount = std::max(sourceLevel, destinationLevel) + levelCount - lowLevel;
		barriers[0].subresourceRange.baseArrayLayer = lowSlice;
		barriers[0].subresourceRange.layerCount = std::max(sourceSlice, destinationSlice) + sliceCount - lowSlice;
		barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		barrierCount = 1;
	}

	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, barrierCount, barriers);

	// now encode the copy

	std::vector<VkImageCopy> copyInfos(levelCount);

	for (size_t i = 0; i < levelCount; ++i) {
		auto& copyInfo = copyInfos[i];
		copyInfo.srcSubresource.aspectMask = aspect;
		copyInfo.srcSubresource.mipLevel = sourceLevel + i;
		copyInfo.srcSubresource.baseArrayLayer = sourceSlice;
		copyInfo.srcSubresource.layerCount = sliceCount;
		copyInfo.srcOffset.x = sourceOrigin.x;
		copyInfo.srcOffset.y = sourceOrigin.y;
		copyInfo.srcOffset.z = sourceOrigin.z;
		copyInfo.dstSubresource.aspectMask = aspect;
		copyInfo.dstSubresource.mipLevel = destinationLevel + i;
		copyInfo.dstSubresource.baseArrayLayer = destinationSlice;
		copyInfo.dstSubresource.layerCount = sliceCount;
		copyInfo.dstOffset.x = destinationOrigin.x;
		copyInfo.dstOffset.y = destinationOrigin.y;
		copyInfo.dstOffset.z = destinationOrigin.z;
		copyInfo.extent = levelExtent(i);
	}

	DynamicVK::vkCmdCopyImage(cmdbuf->commandBuffer(), privateSource->image(), sourceLayout, privateDest->image(), destinationLayout, copyInfos.size(), copyInfos.data());

	// finally, transition the images back to their original layouts

	barriers[0].oldLayout = sourceLayout;
	barriers[0].newLayout = privateSource->imageLayout();
	barriers[0].srcAccessMask = sameImage ? (VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT) : VK_ACCESS_TRANSFER_READ_BIT;
	// TODO: relax this mask if possible
	barriers[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

	barriers[1].oldLayout = destinationLayout;
	barriers[1].newLayout = privateDest->imageLayout();
	barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	// TODO: relax this mask if possible
	barriers[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, barrierCount, barriers);
	releaseTexture(*cmdbuf, privateSource);
	releaseTexture(*cmdbuf, privateDest);
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Texture>& source, const std::shared_ptr<Texture>& destination) {
	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateSource = std::dynamic_pointer_cast<PrivateTexture>(source);
	auto privateDest = std::dynamic_pointer_cast<PrivateTexture>(destination);
	size_t sourceMipLevel = SIZE_MAX;
	size_t destMipLevel = SIZE_MAX;

	// find the first identical mip levels
	for (size_t i = 0; i < source->mipmapLevelCount(); ++i) {
		size_t mipFactor = 1ull << i;
		size_t sourceWidth = source->width() / mipFactor;
		size_t sourceHeight = source->height() / mipFactor;
		size_t sourceDepth = source->depth() / mipFactor;

		if (sourceWidth == destination->width() && sourceHeight == destination->height() && sourceDepth == destination->depth()) {
			sourceMipLevel = i;
			destMipLevel = 0;
			break;
		}
	}

	if (sourceMipLevel == SIZE_MAX && destMipLevel == SIZE_MAX) {
		for (size_t i = 0; i < destination->mipmapLevelCount(); ++i) {
			size_t mipFactor = 1ull << i;
			size_t destWidth = destination->width() / mipFactor;
			size_t destHeight = destination->height() / mipFactor;
			size_t destDepth = destination->depth() / mipFactor;

			if (destWidth == source->width() && destHeight == source->height() && destDepth == source->depth()) {
				sourceMipLevel = 0;
				destMipLevel = i;
				break;
			}
		}
	}

	if (sourceMipLevel == SIZE_MAX && destMipLevel == SIZE_MAX) {
		// not sure what's supposed to happen in this case, so just throw an error for now.
		throw std::runtime_error("Invalid copy operation: source and destination textures have no mip levels with identical sizes");
	}

	size_t sourceMipCount = source->mipmapLevelCount() - sourceMipLevel;
	size_t destMipCount = destination->mipmapLevelCount() - destMipLevel;
	size_t mipCount = std::min(sourceMipCount, destMipCount);
	size_t sliceCount = std::min(privateSource->vulkanArrayLength(), privateDest->vulkanArrayLength());

	size_t divisor = static_cast<size_t>(1) << sourceMipLevel;

	copy(source, 0, sourceMipLevel, Origin { 0, 0, 0 }, destination, 0, destMipLevel, Origin { 0, 0, 0 }, sliceCount, mipCount, Size { source->width() / divisor, source->height() / divisor, source->depth() / divisor });
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, size_t sliceCount, size_t levelCount) {
	size_t divisor = static_cast<size_t>(1) << sourceLevel;
	copy(source, sourceSlice, sourceLevel, Origin { 0, 0, 0 }, destination, destinationSlice, destinationLevel, Origin { 0, 0, 0 }, sliceCount, levelCount, Size { source->width() / divisor, source->height() / divisor, source->depth() / divisor });
};

void Indium::PrivateBlitCommandEncoder::copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, Origin sourceOrigin, Size sourceSize, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, Origin destinationOrigin) {
	copy(source, sourceSlice, sourceLevel, sourceOrigin, destination, destinationSlice, destinationLevel, destinationOrigin, 1, 1, sourceSize);
};

void Indium::PrivateBlitCommandEncoder::fillBuffer(const std::shared_ptr<Buffer>& buffer, Range<size_t> range, uint8_t value) {
	auto privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(buffer);
	if (!privateBuffer || privateBuffer->device() != _privateDevice) return;
	if (range.length > std::numeric_limits<size_t>::max() - range.start) {
		throw std::invalid_argument("the fill range overflows");
	}
	// The range in the Metal encoder is clipped before it reaches Vulkan.
	if (range.start >= privateBuffer->length()) return;
	range.length = std::min(range.length, privateBuffer->length() - range.start);
	if (!range.length) return;
	auto cmdbuf = _privateCommandBuffer.lock();
	cmdbuf->retainResource(privateBuffer);
	uint32_t value32 =
		((uint32_t)value << 24) |
		((uint32_t)value << 16) |
		((uint32_t)value <<  8) |
		((uint32_t)value <<  0)
		;

	useBuffer(*cmdbuf, privateBuffer, range.start, range.length, true);
	flushUses(*cmdbuf);

	// Vulkan fills whole words at word offsets of the VkBuffer: fill the words the range covers, and copy the bytes
	// before and after them (at most 3 each) from a host-filled buffer (the host's writes are visible to the submission).
	const VkDeviceSize start = range.start + privateBuffer->bufferOffset();
	const VkDeviceSize end = start + range.length;
	const VkDeviceSize wordsStart = std::min((start + 3) & ~VkDeviceSize(3), end);
	const VkDeviceSize wordsEnd = std::max(end & ~VkDeviceSize(3), wordsStart);

	if (wordsEnd > wordsStart) {
		DynamicVK::vkCmdFillBuffer(cmdbuf->commandBuffer(), privateBuffer->buffer(), wordsStart, wordsEnd - wordsStart, value32);
	}

	VkBufferCopy edges[2] {};
	uint32_t edgeCount = 0;
	if (wordsStart > start) {
		edges[edgeCount].dstOffset = start;
		edges[edgeCount++].size = wordsStart - start;
	}
	if (end > wordsEnd) {
		edges[edgeCount].dstOffset = wordsEnd;
		edges[edgeCount++].size = end - wordsEnd;
	}
	if (edgeCount > 0) {
		auto scratch = std::dynamic_pointer_cast<PrivateBuffer>(_privateDevice->newBuffer(3, ResourceOptions::StorageModeShared));
		memset(scratch->contents(), value, 3);
		cmdbuf->retainResource(scratch);
		DynamicVK::vkCmdCopyBuffer(cmdbuf->commandBuffer(), scratch->buffer(), privateBuffer->buffer(), edgeCount, edges);
	}
};

namespace {
	/** Makes every write recorded before it available to the host, as a read of mapped memory after completion needs. */
	void hostReadBarrier(VkCommandBuffer commandBuffer) {
		VkMemoryBarrier barrier {};
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		Indium::DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
	}
};

void Indium::PrivateBlitCommandEncoder::synchronize(const std::shared_ptr<Buffer>& buffer) {
	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(buffer);
	if (!privateBuffer) {
		throw std::invalid_argument("synchronize of a buffer from another device");
	}
	cmdbuf->retainResource(privateBuffer);
	useBuffer(*cmdbuf, privateBuffer, 0, privateBuffer->length(), false);
	flushUses(*cmdbuf);
	hostReadBarrier(cmdbuf->commandBuffer());
	cmdbuf->invalidateForHostOnCompletion(privateBuffer);
};

void Indium::PrivateBlitCommandEncoder::synchronize(const std::shared_ptr<Texture>& texture) {
	auto cmdbuf = _privateCommandBuffer.lock();
	auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
	if (!privateTexture) {
		throw std::invalid_argument("synchronize of a texture from another device");
	}
	cmdbuf->retainResource(privateTexture);
	cmdbuf->noteTextureReference(privateTexture);
	useTexture(*cmdbuf, privateTexture, false);
	flushUses(*cmdbuf);
	hostReadBarrier(cmdbuf->commandBuffer());
	if (auto backing = privateTexture->hostBackingBuffer()) {
		cmdbuf->invalidateForHostOnCompletion(backing);
	}
};

void Indium::PrivateBlitCommandEncoder::generateMipmapsForTexture(const std::shared_ptr<Texture>& texture) {
	auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
	auto cmdbuf = _privateCommandBuffer.lock();

	if (std::find(_readWriteTextures.begin(), _readWriteTextures.end(), texture) == _readWriteTextures.end()) {
		_readWriteTextures.push_back(texture);
	}

	auto aspect = pixelFormatToVkImageAspectFlags(privateTexture->pixelFormat());

	auto texType = texture->textureType();
	bool is1D = texType == TextureType::e1D || texType == TextureType::e1DArray;
	bool is2D = texType == TextureType::e2D || texType == TextureType::e2DArray || texType == TextureType::e2DMultisample || texType == TextureType::e2DMultisampleArray || texType == TextureType::eCube || texType == TextureType::eCubeArray;
	bool is3D = texType == TextureType::e3D;

	// the texture's levels and slices start at these in its image (a view's are a range of its texture's)
	const size_t baseLevel = privateTexture->imageBaseLevel();
	const size_t baseLayer = privateTexture->imageBaseLayer();

	useTexture(*cmdbuf, privateTexture, true);
	flushUses(*cmdbuf);

	//
	// setup the common barrier info for the transitions and perform the initial transition
	//
	// we transition the entire image into transfer_dst_optimal layout and then transition individual mip levels as necessary
	//

	VkImageMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	// TODO: relax srcAccessMask
	barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = privateTexture->imageLayout();
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = privateTexture->image();
	barrier.subresourceRange.aspectMask = aspect;
	barrier.subresourceRange.baseMipLevel = baseLevel;
	barrier.subresourceRange.levelCount = privateTexture->mipmapLevelCount();
	barrier.subresourceRange.baseArrayLayer = baseLayer;
	barrier.subresourceRange.layerCount = privateTexture->vulkanArrayLength();

	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

	// now change the barrier info for the transitions we'll perform in the loop
	barrier.subresourceRange.levelCount = 1;

	int32_t mipWidth = privateTexture->width();
	int32_t mipHeight = privateTexture->height();
	int32_t mipDepth = privateTexture->depth();
	for (size_t i = 1; i < texture->mipmapLevelCount(); ++i) {
		//
		// first, transition the source layer into transfer_src_optimal
		//

		barrier.subresourceRange.baseMipLevel = baseLevel + i - 1;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

		DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

		//
		// now blit it
		//

		VkImageBlit blit {};

		blit.srcOffsets[0] = { 0, 0, 0 };
		blit.srcOffsets[1] = { mipWidth, mipHeight, mipDepth };
		blit.srcSubresource.aspectMask = aspect;
		blit.srcSubresource.mipLevel = baseLevel + i - 1;
		blit.srcSubresource.baseArrayLayer = baseLayer;
		blit.srcSubresource.layerCount = privateTexture->vulkanArrayLength();

		if (mipWidth > 1) {
			mipWidth /= 2;
		} else {
			mipWidth = 1;
		}

		if (is2D || is3D) {
			if (mipHeight > 1) {
				mipHeight /= 2;
			} else {
				mipHeight = 1;
			}
		}

		// XXX: not sure if this is how it's supposed to work for 3D textures, but i'm following the pattern
		if (is3D) {
			if (mipDepth > 1) {
				mipDepth /= 2;
			} else {
				mipDepth = 1;
			}
		}

		blit.dstOffsets[0] = { 0, 0, 0 };
		blit.dstOffsets[1] = { mipWidth, mipHeight, mipDepth };
		blit.dstSubresource.aspectMask = aspect;
		blit.dstSubresource.mipLevel = baseLevel + i;
		blit.dstSubresource.baseArrayLayer = baseLayer;
		blit.dstSubresource.layerCount = privateTexture->vulkanArrayLength();

		// now blit the image
		// TODO: determine the appropriate filter somehow. Metal docs say that the filter is implementation-determined, so we're technically free to use whatever,
		//       but we want to match Metal's behavior exactly.
		DynamicVK::vkCmdBlitImage(cmdbuf->commandBuffer(), privateTexture->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, privateTexture->image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

		// now transition the source level into the image's original layout
		barrier.subresourceRange.baseMipLevel = baseLevel + i - 1;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		// TODO: relax dstAccessMask
		barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		barrier.newLayout = privateTexture->imageLayout();

		DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	}

	// finally, transition the last level into the image's original layout. No blit read it: the last blit wrote it.
	barrier.subresourceRange.baseMipLevel = baseLevel + privateTexture->mipmapLevelCount() - 1;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	// TODO: relax dstAccessMask
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = privateTexture->imageLayout();

	DynamicVK::vkCmdPipelineBarrier(cmdbuf->commandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	releaseTexture(*cmdbuf, privateTexture);
};

void Indium::PrivateBlitCommandEncoder::updateFence(const std::shared_ptr<Fence>& fence) {
	// see checkFence(): nothing to record
	checkFence(fence, _privateDevice);
};

void Indium::PrivateBlitCommandEncoder::waitForFence(const std::shared_ptr<Fence>& fence) {
	checkFence(fence, _privateDevice);
	if (auto commandBuffer = _privateCommandBuffer.lock()) {
		// everything the fence's encoders did, tracked resources or not, is ordered before what follows
		commandBuffer->hazards().fullBarrier(commandBuffer->commandBuffer());
	}
};

void Indium::PrivateBlitCommandEncoder::endEncoding() {
	if (auto commandBuffer = _privateCommandBuffer.lock()) {
		commandBuffer->endEncoderDebugGroups();
		for (const auto& [index, attachment]: _descriptor.sampleBufferAttachments) {
			PrivateCounterSampleBuffer::record(attachment.sampleBuffer, commandBuffer->commandBuffer(), attachment.endOfEncoderSampleIndex, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
		}
		// a tracked encoder leaves nothing to record: what follows waits for what it wrote when it uses it
		if (!commandBuffer->hazardsTracked()) {
			commandBuffer->endUntrackedEncoder();
		}
		commandBuffer->endEncoderSegment(_readOnlyTextures, _readWriteTextures);
	}
};

void Indium::PrivateBlitCommandEncoder::insertDebugSignpost(const std::string& string) {
	if (auto commandBuffer = _privateCommandBuffer.lock()) commandBuffer->encoderInsertDebugSignpost(string);
}

void Indium::PrivateBlitCommandEncoder::pushDebugGroup(const std::string& string) {
	if (auto commandBuffer = _privateCommandBuffer.lock()) commandBuffer->encoderPushDebugGroup(string);
}

void Indium::PrivateBlitCommandEncoder::popDebugGroup() {
	if (auto commandBuffer = _privateCommandBuffer.lock()) commandBuffer->encoderPopDebugGroup();
}

void Indium::PrivateBlitCommandEncoder::sampleCounters(const std::shared_ptr<CounterSampleBuffer>& sampleBuffer, size_t sampleIndex, bool barrier) {
	if (auto commandBuffer = _privateCommandBuffer.lock()) {
		// the sample is taken once the commands before it have finished, whether or not a barrier was asked for
		PrivateCounterSampleBuffer::record(sampleBuffer, commandBuffer->commandBuffer(), sampleIndex, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
	}
};

void Indium::PrivateBlitCommandEncoder::resolveCounters(const std::shared_ptr<CounterSampleBuffer>& sampleBuffer, Range<size_t> range, const std::shared_ptr<Buffer>& destination, size_t destinationOffset) {
	auto samples = std::dynamic_pointer_cast<PrivateCounterSampleBuffer>(sampleBuffer);
	auto privateDest = std::dynamic_pointer_cast<PrivateBuffer>(destination);
	if (!samples || samples->device() != _privateDevice || !privateDest) {
		return;
	}
	if (range.length == 0 || range.start >= samples->sampleCount() || range.length > samples->sampleCount() - range.start) {
		return;
	}
	if (destinationOffset % 4 != 0 || destinationOffset > privateDest->length() || range.length > (privateDest->length() - destinationOffset) / sizeof(uint64_t)) {
		return;
	}
	writeNanoseconds(std::dynamic_pointer_cast<PrivateBuffer>(samples->ticks()), range.start * sizeof(uint64_t), privateDest, destinationOffset, range.length,
		_privateDevice->timestampPeriod(), _privateDevice->timestampValidBits());
};

void Indium::PrivateBlitCommandEncoder::writeNanoseconds(const std::shared_ptr<PrivateBuffer>& source, size_t sourceOffset, const std::shared_ptr<PrivateBuffer>& destination, size_t destinationOffset, size_t count, double period, uint32_t validBits) {
	auto cmdbuf = _privateCommandBuffer.lock();
	if (!cmdbuf) {
		return;
	}
	cmdbuf->retainResource(source);
	cmdbuf->retainResource(destination);

	const size_t size = count * sizeof(uint64_t);

	// ticks that are nanoseconds already are copied
	if (period == 1.0 && validBits >= 64) {
		VkBufferCopy info {};
		info.srcOffset = sourceOffset + source->bufferOffset();
		info.dstOffset = destinationOffset + destination->bufferOffset();
		info.size = size;
		useBuffer(*cmdbuf, destination, destinationOffset, size, true);
		flushUses(*cmdbuf);
		DynamicVK::vkCmdCopyBuffer(cmdbuf->commandBuffer(), source->buffer(), destination->buffer(), 1, &info);
		return;
	}

	if (cmdbuf->hazardsTracked() && isTracked(destination)) {
		cmdbuf->hazards().use(destination->hazardRange(destinationOffset, size), VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
	}
	flushUses(*cmdbuf);
	_privateDevice->timestampConvertKernel().record(cmdbuf->commandBuffer(), source->gpuAddress() + sourceOffset, destination->gpuAddress() + destinationOffset,
		static_cast<uint32_t>(count), period, validBits);
};
