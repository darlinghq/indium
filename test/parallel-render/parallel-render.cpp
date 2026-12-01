// Copyright (C) 2026 Lubos Dolezel
//
// CommandBuffer::parallelRenderCommandEncoder: the encoders of one pass can be used from any thread and in any
// order; their commands run in the order the encoders were made, each starting from the default state, in one pass
// whose load and store actions apply once. Every check compares what a serial pass with one encoder makes with
// what the parallel pass makes.

#include "graphics-spv.h"
#include "textured-spv.h"

#include <indium/indium.hpp>
#include <indium/indium.private.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using namespace Indium;

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

constexpr size_t size = 8;
using Pixels = std::array<uint32_t, size * size>;

std::shared_ptr<Device> device;
std::shared_ptr<CommandQueue> queue;
std::shared_ptr<RenderPipelineState> plain;     // writes red
std::shared_ptr<RenderPipelineState> blendColor; // writes the blend color

struct Target {
	std::shared_ptr<Texture> texture;
	RenderPassDescriptor pass {};
};

// a pass that clears a new target to opaque blue
Target makeTarget() {
	Target target;
	auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, size, size, false);
	descriptor.usage = TextureUsage::RenderTarget | TextureUsage::ShaderRead;
	target.texture = device->newTexture(descriptor);
	target.pass.colorAttachments.emplace_back();
	auto& color = target.pass.colorAttachments.back();
	color.texture = target.texture;
	color.loadAction = LoadAction::Clear;
	color.storeAction = StoreAction::Store;
	color.clearColor = ClearColor(0, 0, 1, 1);
	return target;
}

// the target's pixels after `encode` recorded a pass on it
Pixels run(Target& target, const std::function<void(CommandBuffer&)>& encode) {
	auto commands = queue->commandBuffer();
	encode(*commands);
	auto readback = device->newBuffer(sizeof(Pixels), ResourceOptions::StorageModeShared);
	auto blit = commands->blitCommandEncoder();
	blit->copy(target.texture, 0, 0, Origin { 0, 0, 0 }, Size { size, size, 1 }, readback, 0, size * 4, size * size * 4);
	blit->endEncoding();
	commands->commit();
	commands->waitUntilCompleted();
	Pixels pixels;
	std::memcpy(pixels.data(), readback->contents(), sizeof(Pixels));
	return pixels;
}

constexpr uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
	return r | (g << 8) | (b << 16) | (static_cast<uint32_t>(a) << 24);
}

bool allEqual(const Pixels& pixels, uint32_t value) {
	for (auto pixel: pixels) {
		if (pixel != value) {
			return false;
		}
	}
	return true;
}

// the draw that covers the target (see test/hazard-tracking/graphics.metal)
void drawAll(RenderCommandEncoder& encoder, const std::shared_ptr<RenderPipelineState>& pipeline) {
	encoder.setRenderPipelineState(pipeline);
	encoder.drawPrimitives(PrimitiveType::Triangle, 0, 3);
}

void drawWithBlendColor(RenderCommandEncoder& encoder, float value) {
	encoder.setBlendColor(value, value, value, 1);
	drawAll(encoder, blendColor);
}

std::shared_ptr<Library> loadLibrary() {
	LibraryReflection reflection;
	reflection.functions["triangleVertex"].functionType = FunctionType::Vertex;
	reflection.functions["redFragment"].functionType = FunctionType::Fragment;
	std::string error;
	auto library = device->newLibrary(graphics_spv, graphics_spv_len, reflection, &error);
	if (!library) {
		std::printf("newLibrary: %s\n", error.c_str());
	}
	return library;
}

void run() {
	// --- a parallel pass without encoders is a pass: the load action ran, nothing was drawn
	{
		auto target = makeTarget();
		auto pixels = run(target, [&](CommandBuffer& commands) {
			commands.parallelRenderCommandEncoder(target.pass)->endEncoding();
		});
		report(allEqual(pixels, rgba(0, 0, 255)), "a parallel pass without encoders only clears");
	}

	// --- one encoder: the same as a serial pass
	{
		auto serial = makeTarget();
		auto expected = run(serial, [&](CommandBuffer& commands) {
			auto encoder = commands.renderCommandEncoder(serial.pass);
			drawAll(*encoder, plain);
			encoder->endEncoding();
		});
		auto parallel = makeTarget();
		auto pixels = run(parallel, [&](CommandBuffer& commands) {
			auto pass = commands.parallelRenderCommandEncoder(parallel.pass);
			auto encoder = pass->renderCommandEncoder();
			drawAll(*encoder, plain);
			encoder->endEncoding();
			pass->endEncoding();
		});
		report(allEqual(expected, rgba(255, 0, 0)) && pixels == expected, "one encoder gives what a serial pass gives");
	}

	// --- commands run in the order the encoders were made, not the order they were used or ended in
	{
		auto serial = makeTarget();
		auto expected = run(serial, [&](CommandBuffer& commands) {
			auto encoder = commands.renderCommandEncoder(serial.pass);
			drawWithBlendColor(*encoder, 0.2f);
			drawWithBlendColor(*encoder, 0.6f);
			encoder->endEncoding();
		});
		auto parallel = makeTarget();
		auto pixels = run(parallel, [&](CommandBuffer& commands) {
			auto pass = commands.parallelRenderCommandEncoder(parallel.pass);
			auto first = pass->renderCommandEncoder();
			auto second = pass->renderCommandEncoder();
			// the second encoder is used and ended before the first one is touched
			drawWithBlendColor(*second, 0.6f);
			second->endEncoding();
			drawWithBlendColor(*first, 0.2f);
			first->endEncoding();
			pass->endEncoding();
		});
		report(allEqual(expected, rgba(153, 0, 0)) && pixels == expected, "encoders run in creation order, whatever the order of use");
	}

	// --- an encoder starts from the default state, not from what the one before it left
	{
		auto parallel = makeTarget();
		auto pixels = run(parallel, [&](CommandBuffer& commands) {
			auto pass = commands.parallelRenderCommandEncoder(parallel.pass);
			auto first = pass->renderCommandEncoder();
			first->setScissorRect(ScissorRect { size, size / 2, 0, 0 });
			drawWithBlendColor(*first, 0.5f);
			first->endEncoding();
			auto second = pass->renderCommandEncoder();
			// no scissor rectangle or blend color: the whole target, with a zero blend color
			drawAll(*second, blendColor);
			second->endEncoding();
			pass->endEncoding();
		});
		report(allEqual(pixels, rgba(0, 0, 0, 0)), "an encoder starts with the default scissor rectangle and blend color");
	}

	// --- the encoders can be used from threads at the same time
	{
		constexpr size_t count = 8;
		auto serial = makeTarget();
		auto expected = run(serial, [&](CommandBuffer& commands) {
			auto encoder = commands.renderCommandEncoder(serial.pass);
			for (size_t i = 0; i < count; ++i) {
				encoder->setScissorRect(ScissorRect { size, 1, i, 0 });
				drawWithBlendColor(*encoder, static_cast<float>(i + 1) / 10);
				// the encoder after this one starts with the defaults
				encoder->setScissorRect(ScissorRect { size, size, 0, 0 });
			}
			encoder->endEncoding();
		});
		auto parallel = makeTarget();
		auto pixels = run(parallel, [&](CommandBuffer& commands) {
			auto pass = commands.parallelRenderCommandEncoder(parallel.pass);
			std::vector<std::shared_ptr<RenderCommandEncoder>> encoders;
			for (size_t i = 0; i < count; ++i) {
				encoders.push_back(pass->renderCommandEncoder());
			}
			std::vector<std::thread> threads;
			for (size_t i = count; i-- > 0;) {
				threads.emplace_back([&, i] {
					encoders[i]->setScissorRect(ScissorRect { size, 1, i, 0 });
					drawWithBlendColor(*encoders[i], static_cast<float>(i + 1) / 10);
					encoders[i]->endEncoding();
				});
			}
			for (auto& thread: threads) {
				thread.join();
			}
			pass->endEncoding();
		});
		report(pixels == expected && pixels[1] == rgba(51, 0, 0) && pixels[count - 1] == rgba(204, 0, 0), "eight encoders recorded on eight threads give what a serial pass gives");
	}

	// --- a pass with a store action set on the parallel encoder, and the target kept
	{
		auto target = makeTarget();
		target.pass.colorAttachments[0].storeAction = StoreAction::Unknown;
		auto pixels = run(target, [&](CommandBuffer& commands) {
			auto pass = commands.parallelRenderCommandEncoder(target.pass);
			pass->setColorStoreAction(StoreAction::Store, 0);
			// an attachment that does not exist is ignored
			pass->setColorStoreAction(StoreAction::Store, 5);
			pass->setDepthStoreAction(StoreAction::Store);
			auto encoder = pass->renderCommandEncoder();
			drawAll(*encoder, plain);
			encoder->endEncoding();
			pass->endEncoding();
		});
		report(allEqual(pixels, rgba(255, 0, 0)), "store actions set on the parallel encoder keep the result");
	}

	// --- a sub-encoder asked for after the pass ended is nothing, and ending twice does nothing
	{
		auto target = makeTarget();
		std::shared_ptr<RenderCommandEncoder> late;
		auto pixels = run(target, [&](CommandBuffer& commands) {
			auto pass = commands.parallelRenderCommandEncoder(target.pass);
			auto encoder = pass->renderCommandEncoder();
			drawAll(*encoder, plain);
			encoder->endEncoding();
			pass->endEncoding();
			late = pass->renderCommandEncoder();
			pass->endEncoding();
		});
		report(late == nullptr && allEqual(pixels, rgba(255, 0, 0)), "after the pass ended no encoder is made and ending again does nothing");
	}

	// --- concurrent first-use of a newly created RenderPipelineState across 8 threads
	{
		auto library = loadLibrary();
		RenderPipelineDescriptor desc {};
		desc.vertexFunction = library->newFunction("triangleVertex");
		desc.fragmentFunction = library->newFunction("redFragment");
		desc.colorAttachments.emplace_back();
		desc.colorAttachments[0].pixelFormat = PixelFormat::RGBA8Unorm;

		constexpr size_t iterations = 24;
		constexpr size_t threadCount = 8;
		std::atomic<bool> allOk { true };
		for (size_t iter = 0; iter < iterations; ++iter) {
			auto freshPipeline = device->newRenderPipelineState(desc);
			if (!freshPipeline) {
				allOk = false;
				break;
			}
			std::vector<Target> targets;
			targets.reserve(threadCount);
			for (size_t t = 0; t < threadCount; ++t) {
				targets.push_back(makeTarget());
			}
			std::atomic<size_t> ready { 0 };
			std::atomic<bool> go { false };
			std::vector<std::thread> threads;
			threads.reserve(threadCount);
			for (size_t t = 0; t < threadCount; ++t) {
				threads.emplace_back([&, t] {
					auto commands = queue->commandBuffer();
					auto encoder = commands->renderCommandEncoder(targets[t].pass);
					ready.fetch_add(1, std::memory_order_release);
					while (!go.load(std::memory_order_acquire)) {
					}
					encoder->setRenderPipelineState(freshPipeline);
					if (t % 2 == 1) {
						encoder->setTriangleFillMode(TriangleFillMode::Lines);
						encoder->setDepthClipMode(DepthClipMode::Clamp);
					}
					encoder->drawPrimitives(PrimitiveType::Triangle, 0, 3);
					encoder->endEncoding();
					std::shared_ptr<Buffer> readback;
					if (iter + 1 == iterations && (t % 2 == 0)) {
						readback = device->newBuffer(sizeof(Pixels), ResourceOptions::StorageModeShared);
						auto blit = commands->blitCommandEncoder();
						blit->copy(targets[t].texture, 0, 0, Origin { 0, 0, 0 }, Size { size, size, 1 }, readback, 0, size * 4, sizeof(Pixels));
						blit->endEncoding();
					}
					commands->commit();
					commands->waitUntilCompleted();
					if (readback) {
						Pixels pixels;
						std::memcpy(pixels.data(), readback->contents(), sizeof(Pixels));
						if (!allEqual(pixels, rgba(255, 0, 0))) {
							allOk = false;
						}
					}
				});
			}
			while (ready.load(std::memory_order_acquire) < threadCount) {
			}
			go.store(true, std::memory_order_release);
			for (auto& thread: threads) {
				thread.join();
			}
		}
		report(allOk, "concurrent first use of a new RenderPipelineState on 8 threads");
	}

	// --- depth-only RenderPipelineState (fragmentFunction == nullptr)
	{
		auto library = loadLibrary();
		RenderPipelineDescriptor desc {};
		desc.vertexFunction = library->newFunction("triangleVertex");
		desc.fragmentFunction = nullptr;
		desc.depthAttachmentPixelFormat = PixelFormat::Depth32Float;
		auto depthOnly = device->newRenderPipelineState(desc);

		DepthStencilDescriptor dsDesc {};
		dsDesc.depthWriteEnabled = true;
		dsDesc.depthCompareFunction = CompareFunction::Always;
		auto depthStencil = device->newDepthStencilState(dsDesc);

		auto texDesc = TextureDescriptor::texture2DDescriptor(PixelFormat::Depth32Float, size, size, false);
		texDesc.usage = TextureUsage::RenderTarget;
		auto depthTex = device->newTexture(texDesc);

		RenderPassDescriptor pass {};
		pass.depthAttachment.emplace();
		pass.depthAttachment->texture = depthTex;
		pass.depthAttachment->loadAction = LoadAction::Clear;
		pass.depthAttachment->storeAction = StoreAction::Store;
		pass.depthAttachment->clearDepth = 1.0;

		bool ok = depthOnly && depthStencil && depthTex;
		if (ok) {
			auto readback = device->newBuffer(sizeof(float) * size * size, ResourceOptions::StorageModeShared);
			auto commands = queue->commandBuffer();
			auto encoder = commands->renderCommandEncoder(pass);
			encoder->setRenderPipelineState(depthOnly);
			encoder->setDepthStencilState(depthStencil);
			encoder->drawPrimitives(PrimitiveType::Triangle, 0, 3);
			encoder->endEncoding();
			auto blit = commands->blitCommandEncoder();
			blit->copy(depthTex, 0, 0, Origin { 0, 0, 0 }, Size { size, size, 1 }, readback, 0, size * sizeof(float), sizeof(float) * size * size);
			blit->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();

			std::array<float, size * size> depths {};
			std::memcpy(depths.data(), readback->contents(), sizeof(depths));
			for (float d: depths) {
				if (d != 0.0f) {
					ok = false;
					break;
				}
			}
		}
		report(ok, "depth-only RenderPipelineState with null fragmentFunction");
	}

	// --- shadow buffer-backed texture bound by an earlier sub-encoder survives resetState()
	{
		LibraryReflection reflection;
		reflection.functions["triangleVertex"].functionType = FunctionType::Vertex;
		auto& sampleFrag = reflection.functions["sampleFragment"];
		sampleFrag.functionType = FunctionType::Fragment;
		constexpr size_t noIndex = std::numeric_limits<size_t>::max();
		sampleFrag.bindings.push_back(BindingDescriptor { 0, 0, noIndex, BindingType::Texture, TextureAccessType::Sample });
		sampleFrag.bindings.push_back(BindingDescriptor { 0, 1, noIndex, BindingType::Sampler, TextureAccessType::Sample });
		std::string error;
		auto texLibrary = device->newLibrary(textured_spv, textured_spv_len, reflection, &error);
		RenderPipelineDescriptor desc {};
		if (texLibrary) {
			desc.vertexFunction = texLibrary->newFunction("triangleVertex");
			desc.fragmentFunction = texLibrary->newFunction("sampleFragment");
			desc.colorAttachments.emplace_back();
			desc.colorAttachments[0].pixelFormat = PixelFormat::RGBA8Unorm;
		}
		auto textured = texLibrary ? device->newRenderPipelineState(desc) : nullptr;
		auto sampler = device->newSamplerState(SamplerDescriptor {});
		if (!textured || !sampler) {
			report(false, "the textured pipeline and sampler are made");
		} else {
			constexpr size_t texSize = 4;
			const uint8_t texel[4] = { 32, 160, 224, 255 };
			auto texDesc = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, texSize, texSize, false);
			texDesc.usage = TextureUsage::ShaderRead;
			texDesc.resourceOptions = ResourceOptions::StorageModeShared;
			texDesc.allowGPUOptimizedContents = false;

			struct Candidate {
				size_t offset;
				size_t bytesPerRow;
			};
			constexpr Candidate candidates[] = { { 16, 48 }, { 16, 32 }, { 32, 80 }, { 16, 112 } };
			std::shared_ptr<Buffer> buffer;
			std::shared_ptr<Texture> shadowTex;
			std::shared_ptr<PrivateTexture> privateTex;
			for (const auto& candidate: candidates) {
				auto buf = device->newBuffer(candidate.offset + candidate.bytesPerRow * texSize, ResourceOptions::StorageModeShared);
				auto* bytes = static_cast<uint8_t*>(buf->contents());
				std::memset(bytes, 0, buf->length());
				for (size_t y = 0; y < texSize; ++y) {
					for (size_t x = 0; x < texSize; ++x) {
						std::memcpy(bytes + candidate.offset + y * candidate.bytesPerRow + x * 4, texel, 4);
					}
				}
				auto tex = buf->newTexture(texDesc, candidate.offset, candidate.bytesPerRow);
				auto priv = std::dynamic_pointer_cast<PrivateTexture>(tex);
				if (priv && priv->isBufferShadow()) {
					buffer = std::move(buf);
					shadowTex = std::move(tex);
					privateTex = std::move(priv);
					break;
				}
			}

			if (!privateTex || !privateTex->isBufferShadow()) {
				std::printf("SKIP no shadow buffer-backed texture configuration on this device\n");
			} else {
				auto target = makeTarget();
				auto pixels = run(target, [&](CommandBuffer& commands) {
					auto pass = commands.parallelRenderCommandEncoder(target.pass);
					auto first = pass->renderCommandEncoder();
					first->setRenderPipelineState(textured);
					first->setFragmentTexture(shadowTex, 0);
					first->setFragmentSamplerState(sampler, 0);
					first->drawPrimitives(PrimitiveType::Triangle, 0, 3);
					first->endEncoding();
					auto second = pass->renderCommandEncoder();
					second->setScissorRect(ScissorRect { size - 1, size - 1, 1, 1 });
					drawAll(*second, plain);
					second->endEncoding();
					pass->endEncoding();
				});
				uint32_t expected = rgba(32, 160, 224, 255);
				uint32_t expectedSecond = rgba(255, 0, 0);
				bool ok = (pixels[0] == expected) && (pixels[size * size - 1] == expectedSecond);
				if (!ok) {
					std::printf("  expected pixel[0]=0x%08x got 0x%08x, pixel[last]=0x%08x got 0x%08x\n",
						expected, pixels[0], expectedSecond, pixels[size * size - 1]);
				}
				report(ok, "shadow texture bound in sub-encoder 0 is synced when sub-encoder 1 resets state");
			}
		}
	}
}

} // namespace

int main() {
	Indium::init(nullptr, 0, false);
	{
		auto systemDevice = createSystemDefaultDevice();
		if (!systemDevice) {
			std::printf("SKIP no Vulkan device\n");
			Indium::finit();
			return 0;
		}
		device = systemDevice;
		queue = device->newCommandQueue();

		std::atomic<bool> keepPolling { true };
		std::thread poller([&]() {
			while (keepPolling) {
				device->pollEvents(UINT64_MAX);
			}
		});

		auto library = loadLibrary();
		if (!library) {
			report(false, "the module loads");
		} else {
			RenderPipelineDescriptor descriptor {};
			descriptor.vertexFunction = library->newFunction("triangleVertex");
			descriptor.fragmentFunction = library->newFunction("redFragment");
			descriptor.colorAttachments.emplace_back();
			descriptor.colorAttachments[0].pixelFormat = PixelFormat::RGBA8Unorm;
			plain = device->newRenderPipelineState(descriptor);
			// source color times the blend color: a draw writes the blend color's value in the red channel, whatever was there
			auto& color = descriptor.colorAttachments[0];
			color.blendingEnabled = true;
			color.sourceRGBBlendFactor = BlendFactor::BlendColor;
			color.destinationRGBBlendFactor = BlendFactor::Zero;
			color.sourceAlphaBlendFactor = BlendFactor::BlendColor;
			color.destinationAlphaBlendFactor = BlendFactor::Zero;
			blendColor = device->newRenderPipelineState(descriptor);
			report(plain && blendColor, "the pipelines are made");
			if (plain && blendColor) {
				run();
			}
		}

		keepPolling = false;
		device->wakeupEventLoop();
		poller.join();
		plain.reset();
		blendColor.reset();
		library.reset();
		queue.reset();
		device.reset();
		systemDevice.reset();
	}
	Indium::finit();
	std::printf("%s\n", failures ? "FAILED" : "ALL PASSED");
	return failures ? 1 : 0;
}
