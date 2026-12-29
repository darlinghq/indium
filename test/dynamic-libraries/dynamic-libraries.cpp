// Copyright (C) 2026 Lubos Dolezel
//
// Links the imports of dynlib-main.metallib to dynlib-lib.metallib, runs its compute kernel, and checks the
// scalar, vector, structure, device-pointer, texture and sampler values that cross the library boundary.

#include "dynlib-main.h"
#include "dynlib-lib.h"

#include <indium/indium.hpp>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

unsigned failures;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

}

int main() {
	Indium::init(nullptr, 0, false);
	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		std::atomic<bool> polling { true };
		std::thread pollingThread([&]() {
			while (polling) device->pollEvents(UINT64_MAX);
		});
		std::string error;
		auto mainLibrary = device->newLibrary(dynlib_main_metallib, dynlib_main_metallib_len, &error);
		report(mainLibrary != nullptr, "the importing library loads" + (error.empty() ? std::string() : ": " + error));
		error.clear();
		auto dynamicLibrary = device->newLibrary(dynlib_lib_metallib, dynlib_lib_metallib_len, &error);
		report(dynamicLibrary != nullptr, "the dynamic library loads" + (error.empty() ? std::string() : ": " + error));

		if (mainLibrary && dynamicLibrary) {
			report(dynamicLibrary->isDynamic(), "the container is a dynamic library");
			report(dynamicLibrary->installName() == "@loader_path/dynlib-lib.metallib", "the install name is read");
			report(mainLibrary->dynamicDependencies() == std::vector<std::string> { "@loader_path/dynlib-lib.metallib" },
				"the importing library names its dependency");
			report(mainLibrary->importedFunctions().size() == 3, "the importing library lists all three symbols");
			report(dynamicLibrary->exportedFunctions().size() == 3, "the dynamic library lists all three exports");

			Indium::ComputePipelineDescriptor descriptor {};
			descriptor.computeFunction = mainLibrary->newFunction("useLib");
			bool missing = false;
			try {
				device->newComputePipelineState(descriptor, Indium::PipelineOption::None, nullptr);
			} catch (const std::invalid_argument& exception) {
				missing = std::string(exception.what()).find("missing symbol") != std::string::npos;
			}
			report(missing, "a pipeline without the dynamic library names its missing symbol");

			descriptor.preloadedLibraries = { dynamicLibrary };
			try {
				auto pipeline = device->newComputePipelineState(descriptor, Indium::PipelineOption::None, nullptr);
				report(pipeline != nullptr, "the compute pipeline links the dynamic library");
				if (pipeline) {
					float vectors[4] = { 1, 2, 3, 4 };
					uint32_t integer = 0;
					auto vectorBuffer = device->newBuffer(vectors, sizeof(vectors), Indium::ResourceOptions::StorageModeShared);
					auto integerBuffer = device->newBuffer(&integer, sizeof(integer), Indium::ResourceOptions::StorageModeShared);

					auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, 1, 1, false);
					textureDescriptor.usage = Indium::TextureUsage::ShaderRead;
					auto texture = device->newTexture(textureDescriptor);
					float texel[4] = { 10, 20, 30, 40 };
					texture->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, texel, sizeof(texel));
					auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});

					auto queue = device->newCommandQueue();
					auto commands = queue->commandBuffer();
					auto encoder = commands->computeCommandEncoder();
					encoder->setComputePipelineState(pipeline);
					encoder->setBuffer(vectorBuffer, 0, 0);
					encoder->setBuffer(integerBuffer, 0, 1);
					encoder->setTexture(texture, 0);
					encoder->setSamplerState(sampler, 0);
					encoder->dispatchThreads(Indium::Size { 1, 1, 1 }, Indium::Size { 1, 1, 1 });
					encoder->endEncoding();
					commands->commit();
					commands->waitUntilCompleted();

					float actual[4];
					std::memcpy(actual, vectorBuffer->contents(), sizeof(actual));
					std::memcpy(&integer, integerBuffer->contents(), sizeof(integer));
					report(actual[0] == 12 && actual[1] == 24 && actual[2] == 36 && actual[3] == 48,
						"the linked calls return vector and texture values");
					report(integer == 7, "the linked structure return carries its scalar member");
				}
			} catch (const std::exception& exception) {
				report(false, std::string("the linked pipeline runs: ") + exception.what());
			}

			try {
				Indium::RenderPipelineDescriptor renderDescriptor {};
				renderDescriptor.vertexFunction = mainLibrary->newFunction("full");
				renderDescriptor.fragmentFunction = mainLibrary->newFunction("shadeLib");
				renderDescriptor.vertexPreloadedLibraries = { dynamicLibrary };
				renderDescriptor.fragmentPreloadedLibraries = { dynamicLibrary };
				renderDescriptor.colorAttachments.resize(1);
				renderDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA32Float;
				auto pipeline = device->newRenderPipelineState(renderDescriptor);
				report(pipeline != nullptr, "the render pipeline links the dynamic library");
				if (pipeline) {
					auto targetDescriptor = Indium::TextureDescriptor::texture2DDescriptor(
						Indium::PixelFormat::RGBA32Float, 1, 1, false);
					targetDescriptor.usage = Indium::TextureUsage::RenderTarget;
					targetDescriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
					auto target = device->newTexture(targetDescriptor);
					Indium::RenderPassDescriptor pass {};
					pass.colorAttachments.resize(1);
					pass.colorAttachments[0].texture = target;
					pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
					pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
					auto queue = device->newCommandQueue();
					auto commands = queue->commandBuffer();
					auto encoder = commands->renderCommandEncoder(pass);
					encoder->setRenderPipelineState(pipeline);
					encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
					encoder->endEncoding();
					commands->commit();
					commands->waitUntilCompleted();
					float pixel[4] = {};
					target->getBytes(Indium::Region::make2D(0, 0, 1, 1), 0, pixel, sizeof(pixel));
					report(pixel[0] == 0.5 && pixel[1] == 0.5 && pixel[2] == 0.5 && pixel[3] == 0.5,
						"the linked fragment result is read back");
				}
			} catch (const std::exception& exception) {
				report(false, std::string("the linked render pipeline runs: ") + exception.what());
			}
		}

		polling = false;
		device->wakeupEventLoop();
		pollingThread.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
