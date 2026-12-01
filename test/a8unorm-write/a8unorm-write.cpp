// Copyright (C) 2026 Lubos Dolezel
//
// A8Unorm textures that a shader writes and that a render pass draws into. The format has only an alpha
// channel, so the alpha a kernel writes or a fragment returns is the one stored byte, whatever the other
// channels hold:
//  - a kernel writing float4(r, g, b, a) to an A8Unorm texture stores a;
//  - a render target of A8Unorm stores the alpha the fragment returns, clears to the alpha of the clear
//    colour, blends with the alpha blend factors and honours the alpha bit of the colour write mask only.
// The shaders are mslc's output for a8.metal in this directory.
// A device that has no native A8 format (no VK_KHR_maintenance5, or the format has no features) stores the texture as
// R8: the render target checks run there too, through the alpha-to-red remap of the pipeline, and the shader write
// is refused (the kernel check is skipped). Prints SKIP and exits 0 without a Vulkan device.

#include "a8-spv.h"

#include <indium/indium.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

constexpr size_t width = 8;
constexpr size_t height = 2;
constexpr size_t noIndex = SIZE_MAX;

bool within(uint8_t value, int expected) {
	return std::abs(static_cast<int>(value) - expected) <= 1;
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto all = Indium::copyAllDevices();
		if (all.empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		std::printf("device: %s\n", device->name().c_str());
		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		using Indium::PixelFormat;
		using Indium::TextureUsage;
		auto makeTexture = [&](TextureUsage usage) -> std::shared_ptr<Indium::Texture> {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(PixelFormat::A8Unorm, width, height, false);
			descriptor.usage = usage;
			try {
				return device->newTexture(descriptor);
			} catch (const std::exception&) {
				return nullptr;
			}
		};

		auto writable = makeTexture(TextureUsage::ShaderWrite | TextureUsage::ShaderRead);
		auto target = makeTexture(TextureUsage::RenderTarget | TextureUsage::ShaderRead);
		// a render target works on every device: with VK_FORMAT_A8_UNORM_KHR natively, without it as the red channel of
		// an R8 image the pipeline writes the alpha into. A shader's write to the texture needs the native format.
		report(target != nullptr, "an A8Unorm texture can be made as a render target");
		if (!writable) {
			std::printf("SKIP this device has no native A8Unorm format: shader writes are refused\n");
		}

		Indium::LibraryReflection reflection;
		reflection.functions["fullVertex"].functionType = Indium::FunctionType::Vertex;
		reflection.functions["colorFragment"].functionType = Indium::FunctionType::Fragment;
		auto& kernel = reflection.functions["writeTexel"];
		kernel.functionType = Indium::FunctionType::Kernel;
		kernel.bindings.push_back(Indium::BindingDescriptor { 0, 0, noIndex, Indium::BindingType::Texture, Indium::TextureAccessType::Write });
		std::string error;
		auto library = device->newLibrary(a8_spv, a8_spv_len, reflection, &error);
		report(library != nullptr, "the module loads");
		if (library && target) {
			auto readBack = [&](const std::shared_ptr<Indium::Texture>& texture) {
				std::vector<uint8_t> bytes(width * height, 0xEE);
				texture->getBytes(Indium::Region::make2D(0, 0, width, height), 0, bytes.data(), width);
				return bytes;
			};

			// --- a kernel writes the alpha
			if (writable) {
				auto pipeline = device->newComputePipelineState(library->newFunction("writeTexel"));
				report(pipeline != nullptr, "the write kernel loads");
				std::vector<uint8_t> zeros(width * height, 0);
				writable->replaceRegion(Indium::Region::make2D(0, 0, width, height), 0, zeros.data(), width);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setTexture(writable, 0);
				encoder->dispatchThreads(Indium::Size { width, height, 1 }, Indium::Size { 1, 1, 1 });
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				auto bytes = readBack(writable);
				bool all = true;
				for (size_t y = 0; y < height; ++y) {
					for (size_t x = 0; x < width; ++x) {
						// the kernel writes (0.9, 0.8, 0.7, (x + 1) / 8): only the alpha has somewhere to go
						all = all && within(bytes[y * width + x], static_cast<int>((x + 1) * 255 / 8.0 + 0.5));
					}
				}
				report(all, "a kernel's write to an A8Unorm texture stores the alpha, not the red");
			}

			// --- a render pass draws into it
			auto makePipeline = [&](Indium::ColorWriteMask mask, bool blend) {
				Indium::RenderPipelineDescriptor descriptor {};
				descriptor.vertexFunction = library->newFunction("fullVertex");
				descriptor.fragmentFunction = library->newFunction("colorFragment");
				descriptor.colorAttachments.emplace_back();
				auto& attachment = descriptor.colorAttachments[0];
				attachment.pixelFormat = PixelFormat::A8Unorm;
				attachment.writeMask = mask;
				if (blend) {
					attachment.blendingEnabled = true;
					attachment.sourceRGBBlendFactor = Indium::BlendFactor::One;
					attachment.destinationRGBBlendFactor = Indium::BlendFactor::One;
					attachment.sourceAlphaBlendFactor = Indium::BlendFactor::One;
					attachment.destinationAlphaBlendFactor = Indium::BlendFactor::One;
				}
				return device->newRenderPipelineState(descriptor);
			};

			// the alpha equation alone decides what an A8Unorm attachment stores: the colour factors are Zero/Zero here
			auto makeFactors = [&](Indium::BlendFactor source, Indium::BlendFactor destination) {
				Indium::RenderPipelineDescriptor descriptor {};
				descriptor.vertexFunction = library->newFunction("fullVertex");
				descriptor.fragmentFunction = library->newFunction("colorFragment");
				descriptor.colorAttachments.emplace_back();
				auto& attachment = descriptor.colorAttachments[0];
				attachment.pixelFormat = PixelFormat::A8Unorm;
				attachment.blendingEnabled = true;
				attachment.sourceRGBBlendFactor = Indium::BlendFactor::Zero;
				attachment.destinationRGBBlendFactor = Indium::BlendFactor::Zero;
				attachment.sourceAlphaBlendFactor = source;
				attachment.destinationAlphaBlendFactor = destination;
				return device->newRenderPipelineState(descriptor);
			};

			// The alpha operation, with the alpha factors One/One: what an A8Unorm attachment stores is the alpha equation, so the
			// colour operation (Add here) must not be the one that decides.
			auto makeAlphaOperation = [&](Indium::BlendOperation operation) {
				Indium::RenderPipelineDescriptor descriptor {};
				descriptor.vertexFunction = library->newFunction("fullVertex");
				descriptor.fragmentFunction = library->newFunction("colorFragment");
				descriptor.colorAttachments.emplace_back();
				auto& attachment = descriptor.colorAttachments[0];
				attachment.pixelFormat = PixelFormat::A8Unorm;
				attachment.blendingEnabled = true;
				attachment.sourceRGBBlendFactor = Indium::BlendFactor::Zero;
				attachment.destinationRGBBlendFactor = Indium::BlendFactor::Zero;
				attachment.sourceAlphaBlendFactor = Indium::BlendFactor::One;
				attachment.destinationAlphaBlendFactor = Indium::BlendFactor::One;
				attachment.rgbBlendOperation = Indium::BlendOperation::Add;
				attachment.alphaBlendOperation = operation;
				return device->newRenderPipelineState(descriptor);
			};

			// clears the target to `clearAlpha`, draws the full-target triangle with `pipeline` (the fragment's
			// alpha is 0.5; a null pipeline draws nothing) and returns the bytes
			auto run = [&](float clearAlpha, const std::shared_ptr<Indium::RenderPipelineState>& pipeline) {
				Indium::RenderPassDescriptor pass {};
				pass.colorAttachments.emplace_back();
				pass.colorAttachments[0].texture = target;
				pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
				pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
				// the red, green and blue of the clear colour have no channel to go to
				pass.colorAttachments[0].clearColor = Indium::ClearColor(1, 1, 1, clearAlpha);
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->renderCommandEncoder(pass);
				if (pipeline) {
					encoder->setRenderPipelineState(pipeline);
					// the blend constants differ in every channel, so a factor that takes the wrong one is visible
					encoder->setBlendColor(0.1f, 0.2f, 0.3f, 0.75f);
					encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
				}
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				return readBack(target);
			};
			auto allWithin = [](const std::vector<uint8_t>& bytes, int expected) {
				for (auto byte : bytes) {
					if (!within(byte, expected)) {
						return false;
					}
				}
				return true;
			};

			auto plain = makePipeline(Indium::ColorWriteMask::All, false);
			auto blended = makePipeline(Indium::ColorWriteMask::All, true);
			auto noAlpha = makePipeline(Indium::ColorWriteMask::Red | Indium::ColorWriteMask::Green | Indium::ColorWriteMask::Blue, false);
			auto onlyAlpha = makePipeline(Indium::ColorWriteMask::Alpha, false);
			report(plain && blended && noAlpha && onlyAlpha, "pipelines with an A8Unorm attachment can be made");

			report(allWithin(run(0.25f, nullptr), 64), "clearing an A8Unorm render target stores the clear alpha");
			report(allWithin(run(0.25f, plain), 128), "a fragment's alpha is stored in an A8Unorm render target");
			report(allWithin(run(0.25f, blended), 191), "blending adds the alpha of the fragment to the alpha of the target");
			report(allWithin(run(0.25f, noAlpha), 64), "a write mask without alpha leaves an A8Unorm render target alone");
			report(allWithin(run(0.25f, onlyAlpha), 128), "a write mask of alpha alone writes an A8Unorm render target");

			// source alpha 0.5 (128), destination alpha 0.25 (64), blend constant alpha 0.75
			using Indium::BlendFactor;
			struct Case { BlendFactor source, destination; int expected; const char* name; };
			const Case cases[] = {
				{ BlendFactor::SourceAlpha, BlendFactor::OneMinusSourceAlpha, 96, "source alpha over destination" },
				{ BlendFactor::One, BlendFactor::OneMinusSourceAlpha, 159, "one and one minus source alpha" },
				{ BlendFactor::Zero, BlendFactor::DestinationAlpha, 16, "the destination alpha is the destination's stored byte" },
				{ BlendFactor::One, BlendFactor::OneMinusDestinationAlpha, 175, "one minus the destination alpha is one minus the stored byte" },
				{ BlendFactor::SourceAlphaSaturated, BlendFactor::Zero, 128, "saturated source alpha is 1 for the alpha component" },
				{ BlendFactor::BlendColor, BlendFactor::Zero, 96, "the blend color factor of the alpha equation is the constant's alpha" },
				{ BlendFactor::Zero, BlendFactor::OneMinusBlendColor, 16, "one minus the blend color is one minus the constant's alpha" },
			};
			for (const auto& c : cases) {
				auto factorPipeline = makeFactors(c.source, c.destination);
				report(factorPipeline && allWithin(run(0.25f, factorPipeline), c.expected), c.name);
			}

			// the alpha blend operation of an A8Unorm attachment (Metal applies it to the stored alpha; the colour operation is Add)
			struct OperationCase { Indium::BlendOperation operation; int expected; const char* name; };
			const OperationCase operations[] = {
				{ Indium::BlendOperation::Add, 192, "alpha blend operation Add" },
				{ Indium::BlendOperation::Subtract, 64, "alpha blend operation Subtract is source minus destination" },
				{ Indium::BlendOperation::ReverseSubtract, 0, "alpha blend operation ReverseSubtract is destination minus source" },
				{ Indium::BlendOperation::Min, 64, "alpha blend operation Min" },
				{ Indium::BlendOperation::Max, 128, "alpha blend operation Max" },
			};
			for (const auto& o : operations) {
				auto operationPipeline = makeAlphaOperation(o.operation);
				report(operationPipeline && allWithin(run(0.25f, operationPipeline), o.expected), o.name);
			}
		}

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();

	return failures ? 1 : 0;
}
