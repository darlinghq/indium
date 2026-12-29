// Copyright (C) 2026 Lubos Dolezel

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>

#include <cstring>

#include <atomic>
#include <cstdio>
#include <thread>

static unsigned unenabledCalls;
static VKAPI_ATTR void VKAPI_CALL countLabel(VkCommandBuffer, const VkDebugUtilsLabelEXT*)
{
	++unenabledCalls;
}

static VKAPI_ATTR void VKAPI_CALL countPop(VkCommandBuffer)
{
	++unenabledCalls;
}

int main(int argc, char** argv)
{
	const bool requested = argc == 2 && std::strcmp(argv[1], "enabled") == 0;
	const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	Indium::init(requested ? &extension : nullptr, requested ? 1 : 0, false);
	if (Indium::copyAllDevices().empty()) {
		std::puts("SKIP no device");
		Indium::finit();
		return 0;
	}
	const bool enabled = Indium::DynamicVK::vkGetInstanceProcAddr(Indium::globalInstance, "vkCreateDebugUtilsMessengerEXT") != nullptr;
	if (enabled != requested) {
		std::puts("FAIL debug utils enablement does not match the instance request");
		Indium::finit();
		return 1;
	}
	// A loader can resolve label commands even when its instance did not enable the extension.
	if (!requested) {
		auto& begin = Indium::DynamicVK::vkCmdBeginDebugUtilsLabelEXT;
		auto& insert = Indium::DynamicVK::vkCmdInsertDebugUtilsLabelEXT;
		auto& end = Indium::DynamicVK::vkCmdEndDebugUtilsLabelEXT;
		begin.resolve();
		insert.resolve();
		end.resolve();
		begin.pointer = reinterpret_cast<void*>(countLabel);
		insert.pointer = reinterpret_cast<void*>(countLabel);
		end.pointer = reinterpret_cast<void*>(countPop);
	}
	const std::string label = "debug group";

	{
		auto device = Indium::createSystemDefaultDevice();
		std::atomic<bool> polling { true };
		std::thread events([&] {
			while (polling) device->pollEvents(100000000);
		});
		auto commands = device->newCommandQueue()->commandBuffer();
		commands->pushDebugGroup(label);
		commands->insertDebugSignpost("before encoders");
		auto event = device->newEvent();
		commands->encodeSignalEvent(event, 1);
		auto blit = commands->blitCommandEncoder();
		blit->pushDebugGroup("blit");
		blit->insertDebugSignpost("empty blit");
		blit->popDebugGroup();
		blit->endEncoding();
		auto compute = commands->computeCommandEncoder();
		compute->pushDebugGroup("compute");
		compute->insertDebugSignpost("empty compute");
		compute->popDebugGroup();
		compute->endEncoding();
		auto targetDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 4, 4, false);
		targetDescriptor.usage = Indium::TextureUsage::RenderTarget;
		auto target = device->newTexture(targetDescriptor);
		Indium::RenderPassDescriptor pass;
		pass.colorAttachments.emplace_back();
		pass.colorAttachments[0].texture = target;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		auto parallel = commands->parallelRenderCommandEncoder(pass);
		parallel->pushDebugGroup("parallel");
		auto child = parallel->renderCommandEncoder();
		child->pushDebugGroup(label);
		child->insertDebugSignpost("child commands");
		child->popDebugGroup();
		child->endEncoding();
		parallel->popDebugGroup();
		parallel->endEncoding();
		commands->popDebugGroup();
		commands->commit();
		commands->waitUntilCompleted();
		polling = false;
		device->wakeupEventLoop();
		events.join();
	}
	Indium::finit();
	if (unenabledCalls) {
		std::puts("FAIL called debug label commands without the extension");
		return 1;
	}
	std::puts(requested ? "PASS debug labels were accepted" : "PASS disabled debug labels recorded nothing");
	return 0;
}
