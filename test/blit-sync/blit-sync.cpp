// Copyright (C) 2026 Darling Developers
//
// The barriers of the blit commands order every access to a texture: with synchronization validation on, no command
// of a sequence of mipmap generations and copies is reported as a hazard. In particular the last level of a mipmap
// generation is written by a blit, so the barrier that returns it to the texture's layout waits for that write.
// The sequences also follow a render pass that wrote the texture, in the same command buffer.
// Prints SKIP and exits 0 without a Vulkan device or without the validation layer.

#include <indium/indium.hpp>

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

bool haveValidationLayer() {
	uint32_t count = 0;
	vkEnumerateInstanceLayerProperties(&count, nullptr);
	std::vector<VkLayerProperties> layers(count);
	vkEnumerateInstanceLayerProperties(&count, layers.data());
	for (const auto& layer: layers) {
		if (std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
			return true;
		}
	}
	return false;
}

}

int main() {
	// a submission that never completes is a failure, not a hang
	std::thread([]() {
		std::this_thread::sleep_for(std::chrono::seconds(60));
		std::printf("FAIL timed out\n");
		std::fflush(stdout);
		_exit(1);
	}).detach();

	if (!haveValidationLayer()) {
		std::printf("SKIP no validation layer\n");
		return 0;
	}
	// the layer is put under indium from outside, with its messages in a file of the test's own
	char log[] = "/tmp/indium-blit-sync-XXXXXX";
	int logFile = mkstemp(log);
	if (logFile < 0) {
		std::printf("FAIL mkstemp\n");
		return 1;
	}
	close(logFile);
	setenv("VK_INSTANCE_LAYERS", "VK_LAYER_KHRONOS_validation", 1);
	setenv("VK_LAYER_VALIDATE_SYNC", "1", 1);
	setenv("VK_LAYER_LOG_FILENAME", log, 1);
	auto messages = [&]() {
		std::ifstream file(log);
		std::stringstream text;
		text << file.rdbuf();
		return text.str();
	};

	unsigned failures = 0;
	Indium::init(nullptr, 0, false);

	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			std::printf("SKIP no device\n");
			unlink(log);
			return 0;
		}

		bool keepPollingDevice = true;
		std::thread devicePollingThread([device, &keepPollingDevice]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		auto newTexture = [&](bool mipmapped) {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 8, 8, mipmapped);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			return device->newTexture(descriptor);
		};

		// the hazards reported for one command buffer
		auto check = [&](const char* what, auto encode) {
			auto before = messages().size();
			auto commandBuffer = queue->commandBuffer();
			encode(commandBuffer);
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			auto text = messages().substr(before);
			auto at = text.find("SYNC-HAZARD");
			std::printf("%s %s\n", at == std::string::npos ? "PASS" : "FAIL", what);
			if (at != std::string::npos) {
				std::printf("     %s\n", text.substr(at, 300).c_str());
				++failures;
			}
			std::fflush(stdout);
		};

		auto texture = newTexture(true);
		auto other = newTexture(true);
		auto flat = newTexture(false);
		auto buffer = device->newBuffer(8 * 8 * 4, Indium::ResourceOptions::StorageModeShared);
		std::memset(buffer->contents(), 0x40, 8 * 8 * 4);

		check("a mipmap generation", [&](auto& commandBuffer) {
			auto blit = commandBuffer->blitCommandEncoder();
			blit->generateMipmapsForTexture(texture);
			blit->endEncoding();
		});
		check("two mipmap generations, one after the other", [&](auto& commandBuffer) {
			auto blit = commandBuffer->blitCommandEncoder();
			blit->generateMipmapsForTexture(texture);
			blit->generateMipmapsForTexture(texture);
			blit->endEncoding();
		});
		check("copies to and from a texture whose levels were just generated", [&](auto& commandBuffer) {
			auto blit = commandBuffer->blitCommandEncoder();
			blit->copy(buffer, 0, 8 * 4, 8 * 8 * 4, Indium::Size { 8, 8, 1 }, texture, 0, 0, Indium::Origin { 0, 0, 0 });
			blit->generateMipmapsForTexture(texture);
			blit->copy(texture, 0, 3, Indium::Origin { 0, 0, 0 }, Indium::Size { 1, 1, 1 }, other, 0, 3, Indium::Origin { 0, 0, 0 });
			blit->copy(texture, 0, 3, Indium::Origin { 0, 0, 0 }, Indium::Size { 1, 1, 1 }, buffer, 0, 4, 4);
			blit->copy(texture, 0, 0, Indium::Origin { 0, 0, 0 }, Indium::Size { 8, 8, 1 }, flat, 0, 0, Indium::Origin { 0, 0, 0 });
			blit->copy(flat, 0, 0, Indium::Origin { 0, 0, 0 }, Indium::Size { 8, 8, 1 }, texture, 0, 0, Indium::Origin { 0, 0, 0 });
			blit->copy(flat, 0, 0, Indium::Origin { 0, 0, 0 }, Indium::Size { 8, 8, 1 }, buffer, 0, 8 * 4, 8 * 8 * 4);
			blit->copy(buffer, 0, 8 * 4, 8 * 8 * 4, Indium::Size { 8, 8, 1 }, flat, 0, 0, Indium::Origin { 0, 0, 0 });
			blit->generateMipmapsForTexture(texture);
			blit->endEncoding();
		});
		check("a mipmap generation after a render pass wrote the first level", [&](auto& commandBuffer) {
			Indium::RenderPassDescriptor pass {};
			pass.colorAttachments.resize(1);
			pass.colorAttachments[0].texture = texture;
			pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
			pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
			pass.colorAttachments[0].clearColor = Indium::ClearColor(0.25, 0.5, 0.75, 1);
			auto render = commandBuffer->renderCommandEncoder(pass);
			render->endEncoding();
			auto blit = commandBuffer->blitCommandEncoder();
			blit->generateMipmapsForTexture(texture);
			blit->endEncoding();
		});

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	unlink(log);

	return failures ? 1 : 0;
}
