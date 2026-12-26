// Copyright (C) 2026 Lubos Dolezel
//
// Render passes that resolve four samples into a linear image in a Linux DMA-BUF. GPUs work on blocks of rows
// and touch the rest of the last block when the height is not a multiple of it, so whoever makes the buffer
// leaves room for a few rows after the image. Vulkan must be given that room as well: with only the image in
// the allocation, a GPU that reads the rows after it gets a page fault and the device is lost.
//
// NVIDIA's proprietary driver also refuses some heights of a linear resolve target and leaves pixels unwritten, so
// there the pass resolves into an optimally tiled copy (PrivateDevice::rendersLinearAttachmentsThroughCopies()).
// Other devices are checked both ways. A pass that stores its samples without resolving leaves the buffer alone,
// and one whose first attachment is smaller, which bounds the area it renders to, leaves the rest of the buffer alone.
//
// The buffer is made with udmabuf from a sealed memfd (Linux kernel documentation); without /dev/udmabuf, or
// on a device without the extensions, the test is skipped.

#include <indium/indium.hpp>
#include <indium/device.private.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

constexpr size_t guardRows = 3;
unsigned failures = 0;

void report(bool ok, const char* what, size_t width, size_t height) {
	std::printf("%s %zux%zu: %s\n", ok ? "PASS" : "FAIL", width, height, what);
	std::fflush(stdout);
	failures += !ok;
}

// Returns false if the host cannot make a DMA-BUF.
bool makeBuffer(size_t size, int& dmabuf, uint8_t*& bytes) {
	int memfd = memfd_create("indium-dmabuf-test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (memfd < 0) {
		return false;
	}
	int device = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
	void* mapped = MAP_FAILED;
	if (device >= 0 && ftruncate(memfd, size) == 0 && fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
		udmabuf_create create {};
		create.memfd = static_cast<uint32_t>(memfd);
		create.flags = UDMABUF_FLAGS_CLOEXEC;
		create.size = size;
		dmabuf = ioctl(device, UDMABUF_CREATE, &create);
		mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
	}
	close(memfd);
	if (device >= 0) {
		close(device);
	}
	bytes = static_cast<uint8_t*>(mapped);
	return dmabuf >= 0 && mapped != MAP_FAILED;
}

// Returns false if the device or the host cannot do this.
bool resolveInto(const std::shared_ptr<Indium::Device>& device, size_t width, size_t height) {
	auto privateDevice = std::static_pointer_cast<Indium::PrivateDevice>(device);
	const size_t bytesPerRow = (width * 4 + 255) / 256 * 256;
	const size_t size = (bytesPerRow * (height + guardRows) + 4095) / 4096 * 4096;
	int dmabuf = -1;
	uint8_t* bytes = nullptr;
	if (!makeBuffer(size, dmabuf, bytes)) {
		return false;
	}

	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::BGRA8Unorm_sRGB, width, height, false);
	descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
	descriptor.allowGPUOptimizedContents = false;
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
	auto target = privateDevice->newTextureWithDMABuf(descriptor, dmabuf, 0, bytesPerRow);
	if (!target) {
		close(dmabuf);
		munmap(bytes, size);
		return false;
	}

	descriptor.usage = Indium::TextureUsage::RenderTarget;
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
	descriptor.textureType = Indium::TextureType::e2DMultisample;
	descriptor.sampleCount = 4;
	auto samples = device->newTexture(descriptor);

	auto queue = device->newCommandQueue();
	bool completed = true;
	bool right = true;
	for (unsigned pass = 0; pass < 4 && completed; ++pass) {
		const bool green = pass % 2;
		Indium::RenderPassDescriptor renderPass {};
		Indium::RenderPassColorAttachmentDescriptor attachment {};
		attachment.texture = samples;
		attachment.resolveTexture = target;
		attachment.loadAction = Indium::LoadAction::Clear;
		attachment.storeAction = Indium::StoreAction::MultisampleResolve;
		attachment.clearColor = Indium::ClearColor(green ? 0 : 1, green ? 1 : 0, 0, 1);
		renderPass.colorAttachments.push_back(attachment);
		auto command = queue->commandBuffer();
		auto encoder = command->renderCommandEncoder(renderPass);
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		completed = !privateDevice->deviceLost();

		const uint32_t expected = green ? 0xff00ff00u : 0xffff0000u;
		for (size_t y = 0; y < height && right; ++y) {
			auto row = reinterpret_cast<const uint32_t*>(bytes + y * bytesPerRow);
			for (size_t x = 0; x < width && right; ++x) {
				right = row[x] == expected;
			}
		}
	}
	report(completed, "the command buffers complete", width, height);
	report(right, "the resolved colour is in the buffer up to the last row", width, height);

	// the last pass resolved green; this one clears the samples to red and only stores them
	Indium::RenderPassDescriptor renderPass {};
	Indium::RenderPassColorAttachmentDescriptor attachment {};
	attachment.texture = samples;
	attachment.resolveTexture = target;
	attachment.loadAction = Indium::LoadAction::Clear;
	attachment.storeAction = Indium::StoreAction::Store;
	attachment.clearColor = Indium::ClearColor(1, 0, 0, 1);
	renderPass.colorAttachments.push_back(attachment);
	auto command = queue->commandBuffer();
	command->renderCommandEncoder(renderPass)->endEncoding();
	command->commit();
	command->waitUntilCompleted();
	report(*reinterpret_cast<const uint32_t*>(bytes) == 0xff00ff00u, "a pass that does not resolve leaves the buffer alone", width, height);

	// the buffer is green; this pass resolves red into the area of its smaller first attachment
	descriptor.width = width / 2;
	descriptor.height = height / 2;
	Indium::RenderPassColorAttachmentDescriptor smaller {};
	smaller.texture = device->newTexture(descriptor);
	smaller.loadAction = Indium::LoadAction::Clear;
	smaller.storeAction = Indium::StoreAction::Store;
	attachment.storeAction = Indium::StoreAction::MultisampleResolve;
	renderPass.colorAttachments = { smaller, attachment };
	command = queue->commandBuffer();
	command->renderCommandEncoder(renderPass)->endEncoding();
	command->commit();
	command->waitUntilCompleted();
	bool bounded = true;
	for (size_t y = 0; y < height && bounded; ++y) {
		auto row = reinterpret_cast<const uint32_t*>(bytes + y * bytesPerRow);
		for (size_t x = 0; x < width && bounded; ++x) {
			bounded = row[x] == (x < width / 2 && y < height / 2 ? 0xffff0000u : 0xff00ff00u);
		}
	}
	report(bounded, "a pass with a smaller first attachment resolves into its area only", width, height);

	close(dmabuf);
	target.reset();
	munmap(bytes, size);
	return true;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}
		std::atomic<bool> running { true };
		std::thread polling([&] { while (running) { device->pollEvents(UINT64_MAX); } });
		auto privateDevice = std::static_pointer_cast<Indium::PrivateDevice>(device);
		const bool mustCopy = privateDevice->rendersLinearAttachmentsThroughCopies();
		// the rows after the image are on pages of their own in the first two, and share the last page in the third
		constexpr size_t sizes[][2] = { { 1206, 2622 }, { 1206, 21 }, { 61, 23 } };
		bool possible = true;
		for (bool copies: { false, true }) {
			if (!copies && mustCopy) {
				std::printf("INFO this driver does not resolve into linear images, only the way with copies is checked\n");
				continue;
			}
			std::printf("INFO resolving %s\n", copies ? "into a copy" : "into the image itself");
			privateDevice->setRendersLinearAttachmentsThroughCopies(copies);
			for (size_t i = 0; i < 3 && possible; ++i) {
				possible = resolveInto(device, sizes[i][0], sizes[i][1]);
			}
		}
		if (!possible) {
			std::printf("SKIP the device cannot resolve into a DMA-BUF from this host\n");
		}
		privateDevice.reset();
		running = false;
		device->wakeupEventLoop();
		polling.join();
	}
	Indium::finit();
	std::printf("RESULT failures=%u\n", failures);
	return failures ? 1 : 0;
}
