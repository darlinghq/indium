#pragma once

#include <vulkan/vulkan.h>

#include <indium/device.private.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Indium {
	/**
	 * A single-plane 2D image whose memory is exported as a Linux DMA-BUF, for a consumer that is not Vulkan (an EGL
	 * implementation that imports it with EGL_EXT_image_dma_buf_import_modifiers). The consumer states the DRM format
	 * modifiers it can import; the image is created with the ones among them that Vulkan can also export, and the driver
	 * picks one. Nothing about the modifiers is hardcoded here.
	 *
	 * The consumer gets exported(): the fd, the DRM fourcc, the modifier, the plane's offset and pitch. The image owns
	 * the fd and closes it with the image, so the consumer must not close it and must not use it after the image is
	 * destroyed (EGL's import does not take ownership of the fd; an EGLImage stays valid after the fd is closed).
	 *
	 * Synchronisation is explicit, as drivers such as Asahi's do not attach fences to the DMA-BUF: the producer signals a
	 * SemaphoreExportKind::SyncFd semaphore (PrivateTexture::presentationSemaphoreExport()), the consumer waits for the
	 * sync file (PrivateDevice::exportSemaphoreSyncFd()), and when the consumer is done it hands a sync file back
	 * (PrivateDevice::importSemaphoreSyncFd(), PrivateTexture::setExtraWaitSemaphore()).
	 */
	class DMABufImage {
	public:
		struct Descriptor {
			VkFormat format = VK_FORMAT_UNDEFINED;
			uint32_t width = 0;
			uint32_t height = 0;
			VkImageUsageFlags usage = 0;
			/** The DRM format modifiers the importer accepts for fourccForFormat(format). Empty is an error: the importer must say. */
			std::vector<uint64_t> modifiers;
		};

		struct Export {
			/** Owned by the DMABufImage. */
			int fd = -1;
			uint32_t fourcc = 0;
			uint64_t modifier = 0;
			uint32_t offset = 0;
			uint32_t pitch = 0;
			/** The size of the allocation behind the fd. */
			uint64_t size = 0;
			VkFormat format = VK_FORMAT_UNDEFINED;
			uint32_t width = 0;
			uint32_t height = 0;
		};

		/** DRM_FORMAT_* of the images of a Vulkan format (B8G8R8A8_UNORM is ARGB8888), or 0 when the format has none here. */
		static uint32_t fourccForFormat(VkFormat format);

		/**
		 * The modifiers with which Vulkan can create an exportable image of the size, format and usage: single-plane ones
		 * that support the usage and the extent. Empty when there is none or the device cannot export DMA-BUFs.
		 */
		static std::vector<uint64_t> exportableModifiers(const std::shared_ptr<PrivateDevice>& device, VkFormat format, VkImageUsageFlags usage, uint32_t width, uint32_t height);

		/**
		 * Returns null, and says why in `failure`, when the device cannot export DMA-BUFs, the format has no DRM fourcc, the
		 * modifier lists have nothing in common, or an allocation fails (a large exportable image can run out of device memory).
		 */
		static std::unique_ptr<DMABufImage> create(const std::shared_ptr<PrivateDevice>& device, const Descriptor& descriptor, std::string* failure);

		// Queries exact linear image import and export capability for a Vulkan peer.
		static std::unique_ptr<DMABufImage> createForLinearVulkanPeer(const std::shared_ptr<PrivateDevice>& device,
		                                                            const Descriptor& descriptor, std::string* failure);

		~DMABufImage();
		DMABufImage(const DMABufImage&) = delete;
		DMABufImage& operator=(const DMABufImage&) = delete;

		VkImage image() const { return _image; }
		VkDeviceMemory memory() const { return _memory; }
		const Export& exported() const { return _export; }

	private:
		static std::unique_ptr<DMABufImage> createAllocation(const std::shared_ptr<PrivateDevice>& device,
			const Descriptor& descriptor, bool vulkanPeerLinear, std::string* failure);
		DMABufImage(std::shared_ptr<PrivateDevice> device): _device(std::move(device)) {}

		std::shared_ptr<PrivateDevice> _device;
		VkImage _image = VK_NULL_HANDLE;
		VkDeviceMemory _memory = VK_NULL_HANDLE;
		Export _export;
	};
};
