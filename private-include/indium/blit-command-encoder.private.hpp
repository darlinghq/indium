#pragma once

#include <indium/blit-command-encoder.hpp>

#include <vulkan/vulkan.h>

#include <array>
#include <variant>
#include <vector>

namespace Indium {
	class PrivateCommandBuffer;
	class PrivateDevice;
	class PrivateBuffer;

	class PrivateBlitCommandEncoder: public BlitCommandEncoder {
	private:
		// the command buffer always outlives us
		std::weak_ptr<PrivateCommandBuffer> _privateCommandBuffer;
		std::shared_ptr<PrivateDevice> _privateDevice;
		BlitPassDescriptor _descriptor;

		void copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, Origin sourceOrigin, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, Origin destinationOrigin, size_t sliceCount, size_t levelCount, Size size);

	public:
		PrivateBlitCommandEncoder(std::shared_ptr<PrivateCommandBuffer> commandBuffer);
		PrivateBlitCommandEncoder(std::shared_ptr<PrivateCommandBuffer> commandBuffer, const BlitPassDescriptor& descriptor);
		~PrivateBlitCommandEncoder();

		virtual void copy(const std::shared_ptr<Buffer>& source, size_t sourceOffset, const std::shared_ptr<Buffer>& destination, size_t destinationOffset, size_t size) override;
		virtual void copy(const std::shared_ptr<Buffer>& source, size_t sourceOffset, size_t sourceBytesPerRow, size_t sourceBytesPerImage, Size sourceSize, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, Origin destinationOrigin, BlitOption options = BlitOption::None) override;
		virtual void copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, Origin sourceOrigin, Size sourceSize, const std::shared_ptr<Buffer>& destination, size_t destinationOffset, size_t destinationBytesPerRow, size_t destinationBytesPerImage, BlitOption options = BlitOption::None) override;
		virtual void copy(const std::shared_ptr<Texture>& source, const std::shared_ptr<Texture>& destination) override;
		virtual void copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, size_t sliceCount, size_t levelCount) override;
		virtual void copy(const std::shared_ptr<Texture>& source, size_t sourceSlice, size_t sourceLevel, Origin sourceOrigin, Size sourceSize, const std::shared_ptr<Texture>& destination, size_t destinationSlice, size_t destinationLevel, Origin destinationOrigin) override;
		virtual void fillBuffer(const std::shared_ptr<Buffer>& buffer, Range<size_t> range, uint8_t value) override;
		virtual void generateMipmapsForTexture(const std::shared_ptr<Texture>& texture) override;
		virtual void synchronize(const std::shared_ptr<Buffer>& buffer) override;
		virtual void synchronize(const std::shared_ptr<Texture>& texture) override;
		virtual void sampleCounters(const std::shared_ptr<CounterSampleBuffer>& sampleBuffer, size_t sampleIndex, bool barrier) override;
		virtual void resolveCounters(const std::shared_ptr<CounterSampleBuffer>& sampleBuffer, Range<size_t> range, const std::shared_ptr<Buffer>& destination, size_t destinationOffset) override;

		/**
		 * Writes `count` timestamps of `source` from byte `sourceOffset` to `destination` at `destinationOffset`,
		 * as nanoseconds: the low `validBits` bits of each, times `period`.
		 */
		void writeNanoseconds(const std::shared_ptr<PrivateBuffer>& source, size_t sourceOffset, const std::shared_ptr<PrivateBuffer>& destination, size_t destinationOffset, size_t count, double period, uint32_t validBits);

		virtual void updateFence(const std::shared_ptr<Fence>& fence) override;
		virtual void waitForFence(const std::shared_ptr<Fence>& fence) override;
		virtual void insertDebugSignpost(const std::string& string) override;
		virtual void pushDebugGroup(const std::string& string) override;
		virtual void popDebugGroup() override;

		virtual void endEncoding() override;

		INDIUM_PROPERTY_OBJECT_VECTOR(Texture, r, R,eadOnlyTextures);
		INDIUM_PROPERTY_OBJECT_VECTOR(Texture, r, R,eadWriteTextures);
	};
};
