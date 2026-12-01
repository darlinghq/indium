// Copyright (C) 2026 Lubos Dolezel
//
// A texture whose images a consumer outside Vulkan reads (what QuartzCore's drawables are): through the command buffer
// the texture's presentation semaphore is exportable as a sync file when the texture says SemaphoreExportKind::SyncFd,
// a view of it says the same, a texture that does not ask gets no exportable semaphore, and a texture that is handed
// back (setExtraWaitSemaphore) is still usable by the next submission. Prints SKIP without DMA-BUF export support.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/texture.private.hpp>
#include <indium/dmabuf-export.private.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>

#include <cstring>
#include <type_traits>

#include <poll.h>
#include <unistd.h>

using namespace Indium;

namespace {

unsigned failures = 0;

// The vtable offset of a virtual member function. A pointer to one holds the byte offset into the vtable plus one in its
// first word on x86 (Itanium C++ ABI), and the offset itself with the low bit of the second word set on ARM. -1 for
// anything else.
template<typename F>
intptr_t slotOf(F function) {
	static_assert(sizeof(F) == 2 * sizeof(intptr_t), "a pointer to a member function is two words");
	intptr_t words[2];
	std::memcpy(words, &function, sizeof(function));
#if defined(__aarch64__) || defined(__arm__)
	return (words[1] & 1) ? words[0] : -1;
#else
	return (words[0] & 1) ? words[0] - 1 : -1;
#endif
}

template<typename T, typename = void>
struct HasIsPresentable: std::false_type {};
template<typename T>
struct HasIsPresentable<T, std::void_t<decltype(&T::isPresentable)>>: std::true_type {};

template<typename T>
intptr_t isPresentableSlot(std::true_type) { return slotOf(&T::isPresentable); }
template<typename T>
intptr_t isPresentableSlot(std::false_type) { return -1; }

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

// A texture over an exportable image, as a compositor's drawable is. `kind` is what it asks for.
class ExportedTexture: public PrivateTexture {
	std::unique_ptr<DMABufImage> _image;
	VkImageView _view = VK_NULL_HANDLE;
	size_t _width, _height;
	SemaphoreExportKind _kind;

public:
	// how often the command buffer asked what its presentation semaphore has to be exportable as
	mutable std::atomic<int> asked { 0 };

	ExportedTexture(std::shared_ptr<PrivateDevice> device, std::unique_ptr<DMABufImage> image, size_t width, size_t height, SemaphoreExportKind kind):
		PrivateTexture(device), _image(std::move(image)), _width(width), _height(height), _kind(kind)
	{
		VkImageViewCreateInfo info {};
		info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		info.image = _image->image();
		info.viewType = VK_IMAGE_VIEW_TYPE_2D;
		info.format = VK_FORMAT_R8G8B8A8_UNORM;
		info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		DynamicVK::vkCreateImageView(device->device(), &info, nullptr, &_view);

		// UNDEFINED -> GENERAL, the layout imageLayout() promises
		VkCommandBuffer commands;
		VkCommandBufferAllocateInfo allocate {};
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = device->oneshotCommandPool();
		allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocate.commandBufferCount = 1;
		std::lock_guard poolLock(device->oneshotCommandPoolMutex());
		DynamicVK::vkAllocateCommandBuffers(device->device(), &allocate, &commands);
		VkCommandBufferBeginInfo begin {};
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		DynamicVK::vkBeginCommandBuffer(commands, &begin);
		VkImageMemoryBarrier barrier {};
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = _image->image();
		barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		DynamicVK::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		DynamicVK::vkEndCommandBuffer(commands);
		VkSubmitInfo submit {};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &commands;
		std::lock_guard queueLock(device->graphicsQueueMutex());
		DynamicVK::vkQueueSubmit(device->graphicsQueue(), 1, &submit, VK_NULL_HANDLE);
		DynamicVK::vkQueueWaitIdle(device->graphicsQueue());
		DynamicVK::vkFreeCommandBuffers(device->device(), device->oneshotCommandPool(), 1, &commands);
	}

	~ExportedTexture() {
		DynamicVK::vkDestroyImageView(_device->device(), _view, nullptr);
	}

	virtual VkImageView imageView() override { return _view; }
	virtual VkImage image() override { return _image->image(); }
	virtual VkImageLayout imageLayout() override { return VK_IMAGE_LAYOUT_GENERAL; }
	virtual TextureType textureType() const override { return TextureType::e2D; }
	virtual PixelFormat pixelFormat() const override { return PixelFormat::RGBA8Unorm; }
	virtual size_t width() const override { return _width; }
	virtual size_t height() const override { return _height; }
	virtual size_t depth() const override { return 1; }
	virtual size_t mipmapLevelCount() const override { return 1; }
	virtual size_t arrayLength() const override { return 1; }
	virtual size_t sampleCount() const override { return 1; }
	virtual bool framebufferOnly() const override { return false; }
	virtual TextureUsage usage() const override { return TextureUsage::RenderTarget | TextureUsage::ShaderRead; }
	virtual bool allowGPUOptimizedContents() const override { return true; }
	virtual bool shareable() const override { return false; }
	virtual TextureSwizzleChannels swizzle() const override { return {}; }
	virtual void replaceRegion(Region, size_t, const void*, size_t) override { throw std::runtime_error("not supported"); }
	virtual void replaceRegion(Region, size_t, size_t, const void*, size_t, size_t) override { throw std::runtime_error("not supported"); }

	virtual SemaphoreExportKind presentationSemaphoreExport() const override {
		++asked;
		return _kind;
	}
};

RenderPassDescriptor clearPass(std::shared_ptr<Texture> texture) {
	RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments.back().texture = texture;
	pass.colorAttachments.back().loadAction = LoadAction::Clear;
	pass.colorAttachments.back().storeAction = StoreAction::Store;
	pass.colorAttachments.back().clearColor = ClearColor(0, 0.5, 1, 1);
	return pass;
}

void render(const std::shared_ptr<CommandQueue>& queue, const std::shared_ptr<Texture>& target) {
	auto commands = queue->commandBuffer();
	commands->renderCommandEncoder(clearPass(target))->endEncoding();
	commands->commit();
	commands->waitUntilCompleted();
}

bool syncFileCompletes(int fd) {
	if (fd < 0) {
		return true;
	}
	pollfd p { fd, POLLIN, 0 };
	bool done = poll(&p, 1, 5000) == 1 && (p.revents & POLLIN);
	close(fd);
	return done;
}

std::shared_ptr<ExportedTexture> makeTexture(const std::shared_ptr<PrivateDevice>& device, SemaphoreExportKind kind) {
	DMABufImage::Descriptor descriptor;
	descriptor.format = VK_FORMAT_R8G8B8A8_UNORM;
	descriptor.width = 32;
	descriptor.height = 16;
	descriptor.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	descriptor.modifiers = DMABufImage::exportableModifiers(device, descriptor.format, descriptor.usage, 32, 16);
	auto image = DMABufImage::create(device, descriptor, nullptr);
	if (!image) {
		return nullptr;
	}
	return std::make_shared<ExportedTexture>(device, std::move(image), 32, 16, kind);
}

}

int main() {
	std::thread([]() {
		std::this_thread::sleep_for(std::chrono::seconds(60));
		std::printf("FAIL timed out\n");
		std::fflush(stdout);
		_exit(1);
	}).detach();

	Indium::init(nullptr, 0, false);
	{
		auto device = std::static_pointer_cast<PrivateDevice>(createSystemDefaultDevice());
		if (!device || !device->supportsDMABufExport()) {
			std::printf("SKIP %s\n", device ? "no DMA-BUF export" : "no device");
			device.reset();
			Indium::finit();
			return 0;
		}

		// A library built against an older header calls the slots it knows: a new virtual function of PrivateTexture goes after all
		// the others. When #114 (isPresentable) and this change are both merged, whichever came second has to be declared last.
		{
			const intptr_t exportSlot = slotOf(&PrivateTexture::presentationSemaphoreExport);
			const intptr_t lastOther = slotOf(&PrivateTexture::mayBeWrittenByShader);
			std::printf("INFO vtable offsets: presentationSemaphoreExport %ld, mayBeWrittenByShader %ld\n", (long)exportSlot, (long)lastOther);
			report(exportSlot >= 0 && lastOther >= 0 && exportSlot > lastOther, "presentationSemaphoreExport() is declared after mayBeWrittenByShader()");
			if (HasIsPresentable<PrivateTexture>::value) {
				report(exportSlot > isPresentableSlot<PrivateTexture>(HasIsPresentable<PrivateTexture>()), "presentationSemaphoreExport() is declared after isPresentable() (move the declaration down by hand when rebasing over it)");
			}
		}

		bool keepPolling = true;
		std::thread polling([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		// 1. what the texture asks for is what its submission signals: exportable as a sync file
		auto texture = makeTexture(device, SemaphoreExportKind::SyncFd);
		if (!texture) {
			std::printf("SKIP no exportable image\n");
		} else {
			report(texture->presentationSemaphoreExport() == SemaphoreExportKind::SyncFd, "the texture asks for a sync file semaphore");
			render(queue, texture);
			auto semaphore = texture->synchronizePresentation();
			report(semaphore != nullptr, "a submission that renders into the texture leaves a presentation semaphore");
			int fd = -2;
			report(semaphore && device->exportSemaphoreSyncFd(semaphore->semaphore, fd), "the presentation semaphore exports as a sync file (it is a SYNC_FD semaphore)");
			report(syncFileCompletes(fd), "the sync file completes");

			// 2. a view of the texture asks for what the texture does, and rendering through it signals the texture's semaphore
			auto view = std::dynamic_pointer_cast<PrivateTexture>(texture->newTextureView(PixelFormat::RGBA8Unorm));
			report(view && view->presentationSemaphoreExport() == SemaphoreExportKind::SyncFd, "a view forwards the texture's semaphore kind");
			if (view) {
				render(queue, view);
				auto viewSemaphore = texture->synchronizePresentation();
				fd = -2;
				report(viewSemaphore && device->exportSemaphoreSyncFd(viewSemaphore->semaphore, fd) && syncFileCompletes(fd), "rendering through a view leaves the texture an exportable semaphore");
			}

			// 3. handed back by a consumer that read it: the next submission waits for the semaphore and completes
			auto handedBack = device->getWrappedBinarySemaphore();
			report(device->importSemaphoreSyncFd(handedBack->semaphore, -1), "a hand-back semaphore imports");
			texture->setExtraWaitSemaphore(handedBack);
			report(handedBack.use_count() >= 2, "the texture holds the hand-back semaphore until a submission takes it");
			render(queue, texture);
			report(true, "a submission after the hand-back completes");
			auto after = texture->synchronizePresentation();
			fd = -2;
			report(after && device->exportSemaphoreSyncFd(after->semaphore, fd) && syncFileCompletes(fd), "and its presentation semaphore is still exportable");
		}

		// 4. the command buffer asks the texture (not a flag of its own) what the semaphore must be exportable as. Mesa's
		// semaphores can be exported as sync files whatever they were created for, so asking is what is checked.
		if (texture) {
			int before = texture->asked;
			render(queue, texture);
			report(texture->asked > before, "a submission asks the texture for the export kind of its presentation semaphore");
		}
		auto plain = makeTexture(device, SemaphoreExportKind::None);
		if (plain) {
			render(queue, plain);
			report(plain->synchronizePresentation() != nullptr && plain->asked > 0, "a texture that asks for no export still gets a presentation semaphore");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		polling.join();
		texture.reset();
		plain.reset();
		queue.reset();
		device.reset();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
