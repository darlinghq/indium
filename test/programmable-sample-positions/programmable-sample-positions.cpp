// Copyright (C) 2026 Lubos Dolezel

#include <indium/indium.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>

int main()
{
	Indium::init(nullptr, 0, false);
	int result = 0;
	{
		if (Indium::copyAllDevices().empty()) {
			std::puts("SKIP no device");
			Indium::finit();
			return 0;
		}
		auto device = Indium::createSystemDefaultDevice();
		auto queue = device->newCommandQueue();
		auto commands = queue->commandBuffer();
		Indium::RenderPassDescriptor pass;
		pass.samplePositions = { { 0.25f, 0.25f }, { 0.75f, 0.75f } };
		try {
			commands->renderCommandEncoder(pass);
			std::puts("FAIL custom positions were accepted without VK_EXT_sample_locations");
			result = 1;
		} catch (const std::runtime_error& error) {
			bool named = std::string(error.what()).find("VK_EXT_sample_locations") != std::string::npos;
			std::puts(named ? "PASS unsupported feature is named" : "FAIL unsupported feature is not named");
			result = named ? 0 : 1;
		}

		auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 4, 4, false);
		textureDescriptor.usage = Indium::TextureUsage::RenderTarget;
		if (device->supportsTextureSampleCount(4)) {
			textureDescriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
			textureDescriptor.textureType = Indium::TextureType::e2DMultisample;
			textureDescriptor.sampleCount = 4;
			pass.samplePositions = { { 0.125f, 0.125f }, { 0.375f, 0.375f }, { 0.625f, 0.625f }, { 0.875f, 0.875f } };
		}
		pass.colorAttachments.emplace_back();
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		try {
			pass.colorAttachments[0].texture = device->newTexture(textureDescriptor);
			if (!pass.colorAttachments[0].texture) throw std::runtime_error("missing render target");
			auto render = commands->renderCommandEncoder(pass);
			if (!render) throw std::runtime_error("missing render encoder");
			render->endEncoding();

			auto parallel = commands->parallelRenderCommandEncoder(pass);
			if (!parallel) throw std::runtime_error("missing parallel render encoder");
			auto child = parallel->renderCommandEncoder();
			if (!child) throw std::runtime_error("missing parallel child encoder");
			child->endEncoding();
			parallel->endEncoding();
			std::puts("PASS render passes can use standard positions");
		} catch (const std::exception& error) {
			std::printf("FAIL standard positions: %s\n", error.what());
			result = 1;
		}
	}
	Indium::finit();
	return result;
}
