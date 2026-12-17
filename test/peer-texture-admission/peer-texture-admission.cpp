// SPDX-FileCopyrightText: 2026 Lubos Dolezel
// SPDX-License-Identifier: MPL-2.0

#include <indium/indium.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/device.private.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <unistd.h>

using namespace Indium;
using Use = PeerTextureAdmission::Use;
using ErrorCode = PrivateCommandBuffer::Error::Code;

static void require(bool result, const char* message)
{
	if (!result) {
		std::fprintf(stderr, "FAIL %s\n", message);
		std::exit(1);
	}
}

static void validateAdmission()
{
	PeerTextureAdmission local(false);
	require(local.admit(Use::Local) && local.admit(Use::Local), "multiple local submissions");
	require(!local.admit(Use::Release), "release while two fences are outstanding");
	local.complete(Use::Local);
	require(!local.admit(Use::Release), "release while one fence is outstanding");
	local.complete(Use::Local);
	require(local.admit(Use::Release) && !local.admit(Use::Local), "release closes local admission");
	local.rollback(Use::Release);
	require(local.admit(Use::Release), "rollback restores local ownership");
	local.publishRelease(true);
	require(!local.admit(Use::Local) && local.admit(Use::Acquire), "foreign ownership requires acquire");
	require(!local.admit(Use::Acquire) && !local.admit(Use::Local), "acquire holds the root until its fence");
	local.rollback(Use::Acquire);
	require(local.admit(Use::Acquire), "rollback restores foreign ownership");
	local.complete(Use::Acquire);
	require(local.admit(Use::Local), "acquire fence restores local admission");
	local.rollback(Use::Local);
	require(local.admit(Use::Release), "rolled back local usage does not hold a fence");
	local.publishRelease(false);
	require(!local.admit(Use::Acquire) && !local.admit(Use::Local), "failed sync export keeps the released image unavailable");

	PeerTextureAdmission imported(true);
	require(!imported.admit(Use::Local) && imported.admit(Use::AcquireAndRelease),
		"an imported root can acquire and release in the same submission");
	imported.publishRelease(true);
	require(imported.admit(Use::AcquireAndRelease), "a peer can return the same texture repeatedly");
	imported.rollback(Use::AcquireAndRelease);
	require(!imported.admit(Use::Local) && imported.admit(Use::Acquire), "cancelled combined transfer restores foreign ownership");

	for (int trial = 0; trial < 64; ++trial) {
		PeerTextureAdmission root(false);
		std::atomic<int> ready { 0 };
		bool localWon = false;
		bool releaseWon = false;
		const auto start = [&] {
			++ready;
			while (ready.load() != 2) {
				std::this_thread::yield();
			}
		};
		std::thread user([&] { start(); localWon = root.admit(Use::Local); });
		std::thread exporter([&] { start(); releaseWon = root.admit(Use::Release); });
		user.join();
		exporter.join();
		require(localWon != releaseWon, "concurrent local use and release cannot both win");
		root.rollback(localWon ? Use::Local : Use::Release);
	}
	puts("PASS production ownership transitions and 64 concurrent admission races");
}

static std::shared_ptr<PrivateCommandBuffer> commands(const std::shared_ptr<CommandQueue>& queue)
{
	return std::static_pointer_cast<PrivateCommandBuffer>(queue->commandBuffer());
}

static bool hasError(const std::shared_ptr<PrivateCommandBuffer>& buffer, ErrorCode code)
{
	const auto error = buffer->error();
	return error && error->code == code;
}

static void fill(const std::shared_ptr<CommandBuffer>& buffer, const std::shared_ptr<Buffer>& target, uint8_t value)
{
	auto blit = buffer->blitCommandEncoder();
	blit->fillBuffer(target, { 0, target->length() }, value);
	blit->endEncoding();
}

static bool allBytes(const std::shared_ptr<Buffer>& buffer, uint8_t value)
{
	const auto* bytes = static_cast<const uint8_t*>(buffer->contents());
	return std::all_of(bytes, bytes + buffer->length(), [=](uint8_t actual) { return actual == value; });
}

static void validateCancellation(const std::shared_ptr<PrivateDevice>& device)
{
	auto queue = device->newCommandQueue();
	auto gate = device->newSharedEvent();
	auto rejectedEvent = device->newSharedEvent();
	auto normalPixels = device->newBuffer(64, ResourceOptions::StorageModeShared);
	auto rejectedPixels = device->newBuffer(64, ResourceOptions::StorageModeShared);
	std::memset(normalPixels->contents(), 0, normalPixels->length());
	std::memset(rejectedPixels->contents(), 0, rejectedPixels->length());

	auto first = commands(queue);
	first->encodeWaitForEvent(gate, 1);
	fill(first, normalPixels, 0x7d);
	auto cancelled = commands(queue);
	cancelled->encodeWaitForEvent(rejectedEvent, 1);
	fill(cancelled, rejectedPixels, 0xcd);
	cancelled->encodeSignalEvent(rejectedEvent, 2);
	auto last = commands(queue);
	std::vector<unsigned> completed;
	first->addCompletedHandler([&](auto) { completed.push_back(1); });
	cancelled->addCompletedHandler([&](auto) {
		require(hasError(cancelled, ErrorCode::Cancelled), "completion handler observes first cause");
		completed.push_back(2);
	});
	last->addCompletedHandler([&](auto) { completed.push_back(3); });
	first->enqueue();
	cancelled->enqueue();
	last->enqueue();
	first->commit();
	require(cancelled->cancel() && !cancelled->cancel(), "cancellation is accepted once");
	cancelled->commit();
	require(hasError(cancelled, ErrorCode::Cancelled), "duplicate operations preserve first cause");
	last->commit();

	gate->setSignaledValue(1);
	cancelled->waitUntilScheduled();
	last->waitUntilCompleted();
	require(completed == std::vector<unsigned> { 1, 2, 3 }, "completion follows normal GPU fence order");
	require(allBytes(normalPixels, 0x7d) && allBytes(rejectedPixels, 0),
		"real GPU readback sees the successful commands only");
	require(!first->error() && !last->error() && rejectedEvent->signaledValue() == 0,
		"cancellation skips recorded waits and signals without changing adjacent commands");
	puts("PASS cancellation preserves GPU completion ordering and submits no cancelled work");
}

static void validatePeerCommands(const std::shared_ptr<PrivateDevice>& device)
{
	auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, 4, 4, false);
	descriptor.resourceOptions = ResourceOptions::StorageModePrivate;
	descriptor.usage = TextureUsage::RenderTarget;
	std::string error;
	auto texture = device->newVulkanPeerTextureWithExport(descriptor, &error);
	if (!texture) {
		std::fprintf(stderr, "Unable to export the peer test texture (%s)\n", error.c_str());
		require(false, "allocate external image");
	}

	auto producer = device->newCommandQueue();
	auto exporter = device->newCommandQueue();
	auto gate = device->newSharedEvent();
	auto use = commands(producer);
	use->encodeWaitForEvent(gate, 1);
	RenderPassDescriptor pass;
	pass.colorAttachments.resize(1);
	pass.colorAttachments[0].texture = texture;
	pass.colorAttachments[0].loadAction = LoadAction::Clear;
	pass.colorAttachments[0].storeAction = StoreAction::Store;
	pass.colorAttachments[0].clearColor = ClearColor(1, 0, 0, 1);
	use->renderCommandEncoder(pass)->endEncoding();
	use->commit();

	auto rejected = commands(exporter);
	bool signaledFailure = false;
	require(rejected->signalExternalTexture(texture, [&](std::optional<int> fd) { signaledFailure = !fd; }),
		"register transfer before commit");
	rejected->commit();
	rejected->waitUntilCompleted();
	require(signaledFailure && hasError(rejected, ErrorCode::PeerTextureBusy),
		"other queue cannot release an admitted, event-blocked texture");
	gate->setSignaledValue(1);
	use->waitUntilCompleted();
	require(!use->error(), "original GPU work completes successfully");

	auto release = commands(exporter);
	std::optional<int> sync;
	require(release->signalExternalTexture(texture, [&](std::optional<int> fd) { sync = fd; }), "register release after fence");
	release->commit();
	release->waitUntilCompleted();
	require(sync && !release->error(), "queue fence enables a real peer release");
	if (*sync >= 0) {
		close(*sync);
	}

	auto foreignUse = commands(producer);
	foreignUse->noteTextureReference(texture);
	foreignUse->commit();
	foreignUse->waitUntilCompleted();
	require(hasError(foreignUse, ErrorCode::PeerTextureBusy), "a released root stays closed to local use");
	puts("PASS hardware peer release refuses a competing queue until its fence");
}

int main(int argc, char** argv)
{
	const bool checkPeerHardware = argc == 2 && std::strcmp(argv[1], "--vulkan-peer") == 0;
	require(argc == 1 || checkPeerHardware, "expected --vulkan-peer or no argument");
	if (!checkPeerHardware) {
		validateAdmission();
	}
	Indium::init(nullptr, 0, false);
	auto device = std::static_pointer_cast<PrivateDevice>(createSystemDefaultDevice());
	if (!device) {
		return 77;
	}
	if (checkPeerHardware && !device->supportsDMABufExport()) {
		puts("SKIP device has no DMA-BUF and SYNC_FD export");
		device.reset();
		Indium::finit();
		return 77;
	}
	std::atomic<bool> polling { true };
	std::thread poller([&] {
		while (polling.load()) {
			device->pollEvents(10000000);
		}
	});
	if (checkPeerHardware) {
		validatePeerCommands(device);
	} else {
		validateCancellation(device);
	}
	polling = false;
	poller.join();
	device.reset();
	Indium::finit();
}
