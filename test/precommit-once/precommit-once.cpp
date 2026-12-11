// A texture is precommitted once per command buffer, however many encoders use it, as read-only or read-write, and
// through a view or the texture itself: a drawable's precommit records a barrier and a full blit each time.

#include <indium/indium.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/device.private.hpp>
#include <indium/texture.private.hpp>

#include <cstdio>
#include <memory>
#include <thread>

using namespace Indium;

namespace {

class CountingTexture: public ConcreteTexture {
public:
	using ConcreteTexture::ConcreteTexture;
	int precommits = 0;
	virtual void precommit(std::shared_ptr<PrivateCommandBuffer> cmdbuf) override {
		++precommits;
	}
};

RenderPassDescriptor passFor(std::shared_ptr<Texture> texture) {
	RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments.back().texture = texture;
	pass.colorAttachments.back().loadAction = LoadAction::Clear;
	pass.colorAttachments.back().storeAction = StoreAction::Store;
	return pass;
}

bool failed = false;

void expect(int actual, const char* what) {
	std::printf("%s %s: %d precommit(s)\n", actual == 1 ? "PASS" : "FAIL", what, actual);
	failed = failed || actual != 1;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	{
		auto device = createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 77;
		}
		auto privateDevice = std::dynamic_pointer_cast<PrivateDevice>(device);
		bool keepPolling = true;
		std::thread polling([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();
		auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, 8, 8, false);
		descriptor.usage = TextureUsage::RenderTarget | TextureUsage::ShaderRead;
		const auto make = [&]() {
			return std::make_shared<CountingTexture>(privateDevice, descriptor);
		};
		const auto run = [&](std::shared_ptr<CommandBuffer> commands) {
			commands->commit();
			commands->waitUntilCompleted();
		};

		{
			auto texture = make();
			auto commands = queue->commandBuffer();
			commands->renderCommandEncoder(passFor(texture))->endEncoding();
			commands->renderCommandEncoder(passFor(texture))->endEncoding();
			run(commands);
			expect(texture->precommits, "two render encoders");

			commands = queue->commandBuffer();
			commands->renderCommandEncoder(passFor(texture))->endEncoding();
			run(commands);
			expect(texture->precommits - 1, "a second command buffer");
		}

		{
			// read-only in the blit encoder (the copy's source), read-write in the render encoder
			auto texture = make();
			auto readback = device->newBuffer(8 * 4 * 8, ResourceOptions::StorageModeShared);
			auto commands = queue->commandBuffer();
			auto blit = commands->blitCommandEncoder();
			blit->copy(texture, 0, 0, Origin { 0, 0, 0 }, Size { 8, 8, 1 }, readback, 0, 8 * 4, 8 * 4 * 8);
			blit->endEncoding();
			commands->renderCommandEncoder(passFor(texture))->endEncoding();
			run(commands);
			expect(texture->precommits, "read-only in one encoder, read-write in another");
		}

		{
			auto texture = make();
			auto view = texture->newTextureView(PixelFormat::RGBA8Unorm);
			auto viewOfView = view->newTextureView(PixelFormat::RGBA8Unorm);
			auto commands = queue->commandBuffer();
			commands->renderCommandEncoder(passFor(view))->endEncoding();
			commands->renderCommandEncoder(passFor(texture))->endEncoding();
			commands->renderCommandEncoder(passFor(viewOfView))->endEncoding();
			run(commands);
			expect(texture->precommits, "a texture, a view and a view of a view");
		}

		keepPolling = false;
		device->wakeupEventLoop();
		polling.join();
	}
	Indium::finit();
	std::printf("%s\n", failed ? "FAIL" : "PASS every texture is precommitted once per command buffer");
	return failed ? 1 : 0;
}
