// Copyright (C) 2026 Lubos Dolezel
//
// A drawable that a command buffer presents is presented, however quickly the GPU completes the command buffer.
// A command buffer that completes before the thread that submitted it has finished the submission is retired by the
// thread that watches for completion, which releases what it was to present: the present used to be lost, and the
// application's layer showed no new frame.
//
// Each of many tiny command buffers presents a drawable that counts its present() calls; each count must reach one.

#include <indium/indium.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

#include <unistd.h>

using namespace Indium;

namespace {

class CountingDrawable: public Drawable {
public:
	std::atomic<int> presents { 0 };
	virtual void present() override { ++presents; }
};

}

int main() {
	std::thread([]() {
		std::this_thread::sleep_for(std::chrono::seconds(120));
		std::printf("FAIL timed out\n");
		std::fflush(stdout);
		_exit(1);
	}).detach();

	Indium::init(nullptr, 0, false);
	unsigned lost = 0;
	constexpr unsigned count = 10000;
	{
		auto device = createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}
		bool keepPolling = true;
		std::thread polling([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();
		auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, 8, 8, false);
		descriptor.usage = TextureUsage::RenderTarget;
		auto target = device->newTexture(descriptor);

		for (unsigned i = 0; i < count; ++i) {
			auto drawable = std::make_shared<CountingDrawable>();
			RenderPassDescriptor pass {};
			pass.colorAttachments.emplace_back();
			pass.colorAttachments.back().texture = target;
			pass.colorAttachments.back().loadAction = LoadAction::Clear;
			pass.colorAttachments.back().storeAction = StoreAction::Store;
			auto commands = queue->commandBuffer();
			commands->renderCommandEncoder(pass)->endEncoding();
			commands->presentDrawable(drawable);
			commands->commit();
			commands->waitUntilCompleted();
			auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			while (drawable->presents == 0 && std::chrono::steady_clock::now() < end) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			if (drawable->presents != 1) {
				++lost;
			}
		}
		std::printf("INFO %u of %u presents were not made exactly once\n", lost, count);

		keepPolling = false;
		device->wakeupEventLoop();
		polling.join();
	}
	Indium::finit();
	std::printf("%s every command buffer's drawable is presented once\n", lost == 0 ? "PASS" : "FAIL");
	return lost == 0 ? 0 : 1;
}
