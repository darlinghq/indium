// Copyright (C) 2026 Lubos Dolezel
//
// Exercises the stage inputs and outputs in shadersrc/stage-io.metal for both committed metallibs.

#include "stage-io-2.3.h"
#include "stage-io-3.1.h"

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t side = 8;
unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	std::fflush(stdout);
	failures += !ok;
}

struct Color {
	float r, g, b, a;
};

struct Run {
	std::shared_ptr<Indium::Device> device;
	std::shared_ptr<Indium::CommandQueue> queue;
	std::shared_ptr<Indium::Library> library;
	std::string version;

	std::shared_ptr<Indium::Texture> colorTarget(size_t width = side, size_t height = side,
		Indium::TextureType type = Indium::TextureType::e2D, size_t layers = 1) {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, width, height, false);
		descriptor.textureType = type;
		descriptor.arrayLength = layers;
		descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		return device->newTexture(descriptor);
	}

	std::shared_ptr<Indium::RenderPipelineState> pipeline(const char* vertex, const char* fragment,
		size_t colors = 1, Indium::PixelFormat depth = Indium::PixelFormat::Invalid,
		Indium::PixelFormat stencil = Indium::PixelFormat::Invalid, size_t samples = 1) {
		Indium::RenderPipelineDescriptor descriptor {};
		descriptor.vertexFunction = library->newFunction(vertex);
		if (fragment) descriptor.fragmentFunction = library->newFunction(fragment);
		descriptor.colorAttachments.resize(colors);
		for (auto& attachment: descriptor.colorAttachments) attachment.pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		descriptor.depthAttachmentPixelFormat = depth;
		descriptor.stencilAttachmentPixelFormat = stencil;
		descriptor.rasterSampleCount = samples;
		return device->newRenderPipelineState(descriptor);
	}

	void encode(const Indium::RenderPassDescriptor& pass, const std::shared_ptr<Indium::RenderPipelineState>& state,
		const std::function<void(Indium::RenderCommandEncoder&)>& body) {
		auto command = queue->commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(state);
		body(*encoder);
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
	}

	std::vector<uint8_t> pixels(const std::shared_ptr<Indium::Texture>& texture, size_t width = side,
		size_t height = side, size_t slice = 0) {
		std::vector<uint8_t> result(width * height * 4, 0xA5);
		texture->getBytes(Indium::Region::make2D(0, 0, width, height), 0, slice, result.data(), width * 4, width * height * 4);
		return result;
	}

	bool solid(const std::shared_ptr<Indium::Texture>& texture, uint8_t r, uint8_t g, uint8_t b,
		uint8_t a = 255, size_t width = side, size_t height = side, size_t slice = 0, unsigned tolerance = 0) {
		auto got = pixels(texture, width, height, slice);
		const uint8_t expected[4] = { r, g, b, a };
		for (size_t i = 0; i < got.size(); ++i) {
			if (std::abs(int(got[i]) - int(expected[i % 4])) > int(tolerance)) return false;
		}
		return true;
	}

	Indium::RenderPassDescriptor colorPass(const std::shared_ptr<Indium::Texture>& target,
		Indium::LoadAction load = Indium::LoadAction::Clear) {
		Indium::RenderPassDescriptor pass {};
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = target;
		pass.colorAttachments[0].loadAction = load;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
		return pass;
	}

	void fullScreen(Indium::RenderCommandEncoder& encoder, const Color& color) {
		encoder.setVertexBytes(&color, sizeof(color), 0);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	}
};

std::shared_ptr<Indium::DepthStencilState> depthState(const std::shared_ptr<Indium::Device>& device,
	Indium::CompareFunction compare, bool write) {
	Indium::DepthStencilDescriptor descriptor {};
	descriptor.depthCompareFunction = compare;
	descriptor.depthWriteEnabled = write;
	return device->newDepthStencilState(descriptor);
}

std::shared_ptr<Indium::DepthStencilState> stencilState(const std::shared_ptr<Indium::Device>& device,
	Indium::CompareFunction compare, Indium::StencilOperation pass, bool write) {
	Indium::StencilDescriptor stencil {};
	stencil.stencilCompareFunction = compare;
	stencil.depthStencilPassOperation = pass;
	stencil.writeMask = write ? UINT32_MAX : 0;
	Indium::DepthStencilDescriptor descriptor {};
	descriptor.frontFaceStencil = stencil;
	descriptor.backFaceStencil = stencil;
	return device->newDepthStencilState(descriptor);
}

void testDepth(Run& run, const char* fragment, float value) {
	auto color = run.colorTarget();
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, side, side, false);
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
	descriptor.usage = Indium::TextureUsage::RenderTarget;
	auto depth = run.device->newTexture(descriptor);
	auto state = run.pipeline("vsPlain", fragment, 1, Indium::PixelFormat::Depth32Float);
	auto pass = run.colorPass(color);
	pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
	pass.depthAttachment->texture = depth;
	pass.depthAttachment->loadAction = Indium::LoadAction::Clear;
	pass.depthAttachment->storeAction = Indium::StoreAction::Store;
	pass.depthAttachment->clearDepth = 1;
	Color red { 1, 0, 0, 1 };
	run.encode(pass, state, [&](auto& encoder) {
		encoder.setDepthStencilState(depthState(run.device, Indium::CompareFunction::Always, true));
		encoder.setVertexBytes(&red, sizeof(red), 0);
		encoder.setFragmentBytes(&value, sizeof(value), 0);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	});
	std::vector<float> depths(side * side, -1);
	depth->getBytes(Indium::Region::make2D(0, 0, side, side), 0, depths.data(), side * sizeof(float));
	bool stored = std::all_of(depths.begin(), depths.end(), [&](float got) { return got == value; });
	report(stored, run.version + " " + fragment + " writes every depth texel");

	auto later = run.pipeline("vsPlain", "fsColor", 1, Indium::PixelFormat::Depth32Float);
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.depthAttachment->loadAction = Indium::LoadAction::Load;
	Color green { 0, 1, 0, 1 };
	run.encode(pass, later, [&](auto& encoder) {
		auto compare = value < 0.5f ? Indium::CompareFunction::Greater : Indium::CompareFunction::Less;
		encoder.setDepthStencilState(depthState(run.device, compare, false));
		run.fullScreen(encoder, green);
	});
	report(run.solid(color, 0, 255, 0), run.version + " " + fragment + " is seen by a later depth test");
}

void testOnlyDepthAndDroppedOutputs(Run& run) {
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, side, side, false);
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
	descriptor.usage = Indium::TextureUsage::RenderTarget;
	auto depth = run.device->newTexture(descriptor);
	Indium::RenderPassDescriptor pass {};
	pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
	pass.depthAttachment->texture = depth;
	pass.depthAttachment->loadAction = Indium::LoadAction::Clear;
	pass.depthAttachment->storeAction = Indium::StoreAction::Store;
	pass.depthAttachment->clearDepth = 1;
	auto only = run.pipeline("vsPlain", "fsOnlyDepth", 0, Indium::PixelFormat::Depth32Float);
	Color value { 0.375f, 0, 0, 1 };
	run.encode(pass, only, [&](auto& encoder) {
		encoder.setDepthStencilState(depthState(run.device, Indium::CompareFunction::Always, true));
		run.fullScreen(encoder, value);
	});
	float got = 0;
	depth->getBytes(Indium::Region::make2D(0, 0, 1, 1), 0, &got, sizeof(float));
	report(got == value.r, run.version + " fsOnlyDepth works without a color attachment");

	auto color = run.colorTarget();
	auto colorOnly = run.colorPass(color);
	float ignoredDepth = 0.25f;
	auto depthDropped = run.pipeline("vsPlain", "fsDepthAny");
	run.encode(colorOnly, depthDropped, [&](auto& encoder) {
		encoder.setVertexBytes(&value, sizeof(value), 0);
		encoder.setFragmentBytes(&ignoredDepth, sizeof(ignoredDepth), 0);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	});
	report(run.solid(color, 96, 0, 0, 255, side, side, 0, 1), run.version + " drops a depth output when no depth attachment exists");

	Indium::RenderPassDescriptor empty {};
	auto noColor = run.pipeline("vsPlain", "fsColor", 0);
	run.encode(empty, noColor, [&](auto& encoder) { run.fullScreen(encoder, value); });
	report(true, run.version + " drops a color output when no color attachment exists");
}

void testStencil(Run& run) {
	auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float_Stencil8, side, side, false);
	textureDescriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
	textureDescriptor.usage = Indium::TextureUsage::RenderTarget;
	auto stencil = run.device->newTexture(textureDescriptor);
	auto color = run.colorTarget();
	auto pass = run.colorPass(color);
	pass.stencilAttachment = Indium::RenderPassStencilAttachmentDescriptor {};
	pass.stencilAttachment->texture = stencil;
	pass.stencilAttachment->loadAction = Indium::LoadAction::Clear;
	pass.stencilAttachment->storeAction = Indium::StoreAction::Store;
	pass.stencilAttachment->clearStencil = 0;
	auto writer = run.pipeline("vsPlain", "fsStencil", 1, Indium::PixelFormat::Invalid, Indium::PixelFormat::Depth32Float_Stencil8);
	Color red { 1, 0, 0, 1 };
	uint32_t seven = 7;
	run.encode(pass, writer, [&](auto& encoder) {
		encoder.setDepthStencilState(stencilState(run.device, Indium::CompareFunction::Always, Indium::StencilOperation::Replace, true));
		encoder.setVertexBytes(&red, sizeof(red), 0);
		encoder.setFragmentBytes(&seven, sizeof(seven), 0);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	});

	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.stencilAttachment->loadAction = Indium::LoadAction::Load;
	auto reader = run.pipeline("vsPlain", "fsColor", 1, Indium::PixelFormat::Invalid, Indium::PixelFormat::Depth32Float_Stencil8);
	Color green { 0, 1, 0, 1 };
	run.encode(pass, reader, [&](auto& encoder) {
		encoder.setDepthStencilState(stencilState(run.device, Indium::CompareFunction::Equal, Indium::StencilOperation::Keep, false));
		encoder.setStencilReferenceValue(seven);
		run.fullScreen(encoder, green);
	});
	report(run.solid(color, 0, 255, 0), run.version + " shader stencil value passes a later per-pixel stencil test");
}

void testMultisample(Run& run, const char* fragment, uint32_t argument, uint8_t expectedRed, unsigned tolerance) {
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
	descriptor.textureType = Indium::TextureType::e2DMultisample;
	descriptor.sampleCount = 4;
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
	descriptor.usage = Indium::TextureUsage::RenderTarget;
	auto multisample = run.device->newTexture(descriptor);
	auto resolved = run.colorTarget();
	auto state = run.pipeline("vsPlain", fragment, 1, Indium::PixelFormat::Invalid, Indium::PixelFormat::Invalid, 4);
	Indium::RenderPassDescriptor pass {};
	pass.colorAttachments.resize(1);
	pass.colorAttachments[0].texture = multisample;
	pass.colorAttachments[0].resolveTexture = resolved;
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.colorAttachments[0].storeAction = Indium::StoreAction::MultisampleResolve;
	pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
	Color red { 1, 0, 0, 1 };
	bool readsMask = std::strcmp(fragment, "fsMaskIn") == 0 || std::strcmp(fragment, "fsMaskPost") == 0;
	run.encode(pass, state, [&](auto& encoder) {
		encoder.setVertexBytes(&red, sizeof(red), 0);
		if (std::strcmp(fragment, "fsMaskOut") == 0) encoder.setFragmentBytes(&argument, sizeof(argument), 0);
		if (readsMask) encoder.setViewport(Indium::Viewport { 0.5, 0, double(side), double(side), 0, 1 });
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	});
	uint8_t expectedAlpha = std::strcmp(fragment, "fsMaskOut") == 0 ? 128 : 255;
	bool correct;
	if (readsMask) {
		// The triangle begins in the middle of the first column, where it covers samples 1 and 3 of the standard
		// pattern: half of the samples hold 10/15. Elsewhere every sample is covered. A driver may split the triangle,
		// so a pixel on the diagonal, which does not cross the two checked by value, can hold less.
		auto got = run.pixels(resolved);
		correct = std::abs(got[0] - 85) <= 2 && got[(side + 1) * 4] == 255;
		for (size_t i = 0; i < side * side; ++i) {
			const uint8_t* pixel = &got[i * 4];
			correct = correct && pixel[1] == 0 && pixel[2] == 0;
			if (i % side == 0) {
				correct = correct && pixel[0] > 0 && pixel[0] <= 87 && std::abs(pixel[3] - 128) <= 2;
			} else {
				correct = correct && pixel[0] > 0 && pixel[3] == 255;
			}
		}
	} else {
		correct = run.solid(resolved, expectedRed, 0, 0, expectedAlpha, side, side, 0, tolerance);
	}
	report(correct,
		run.version + " " + fragment + " has the expected four-sample resolve");
}

void testFragmentInputs(Run& run) {
	testMultisample(run, "fsMaskOut", 0x5, 128, 2);
	testMultisample(run, "fsSample", 0, 128, 2);
	testMultisample(run, "fsMaskIn", 0, 255, 1);
	try {
		testMultisample(run, "fsMaskPost", 0, 255, 1);
	} catch (const std::exception& exception) {
		if (std::string(exception.what()).find("VK_EXT_post_depth_coverage") != std::string::npos) {
			std::printf("SKIP %s post-depth coverage: %s\n", run.version.c_str(), exception.what());
		} else {
			throw;
		}
	}

	auto target = run.colorTarget();
	auto pass = run.colorPass(target);
	Color white { 1, 1, 1, 1 };
	for (const char* fragment: { "fsPrimitive", "fsEarly" }) {
		auto state = run.pipeline("vsPlain", fragment);
		run.encode(pass, state, [&](auto& encoder) { run.fullScreen(encoder, white); });
		bool expected = std::strcmp(fragment, "fsPrimitive") == 0
			? run.solid(target, 255, 0, 0)
			: run.solid(target, 255, 255, 255);
		report(expected, run.version + " " + fragment + " reads or preserves the expected values");
	}
}

void testPostDepthCoverage(Run& run) {
	auto colorDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
	colorDescriptor.textureType = Indium::TextureType::e2DMultisample;
	colorDescriptor.sampleCount = 4;
	colorDescriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
	colorDescriptor.usage = Indium::TextureUsage::RenderTarget;
	auto color = run.device->newTexture(colorDescriptor);
	auto depthDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, side, side, false);
	depthDescriptor.textureType = Indium::TextureType::e2DMultisample;
	depthDescriptor.sampleCount = 4;
	depthDescriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
	depthDescriptor.usage = Indium::TextureUsage::RenderTarget;
	auto depth = run.device->newTexture(depthDescriptor);
	auto resolved = run.colorTarget();

	Indium::RenderPassDescriptor prepare {};
	prepare.colorAttachments.resize(1);
	prepare.colorAttachments[0].texture = color;
	prepare.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	prepare.colorAttachments[0].storeAction = Indium::StoreAction::DontCare;
	prepare.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
	prepare.depthAttachment->texture = depth;
	prepare.depthAttachment->loadAction = Indium::LoadAction::Clear;
	prepare.depthAttachment->storeAction = Indium::StoreAction::Store;
	prepare.depthAttachment->clearDepth = 1;
	auto maskWriter = run.pipeline("vsPlain", "fsMaskOut", 1, Indium::PixelFormat::Depth32Float,
		Indium::PixelFormat::Invalid, 4);
	Color red { 1, 0, 0, 1 };
	uint32_t mask = 0x5;
	run.encode(prepare, maskWriter, [&](auto& encoder) {
		encoder.setDepthStencilState(depthState(run.device, Indium::CompareFunction::Always, true));
		encoder.setVertexBytes(&red, sizeof(red), 0);
		encoder.setFragmentBytes(&mask, sizeof(mask), 0);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	});

	Indium::RenderPassDescriptor check {};
	check.colorAttachments.resize(1);
	check.colorAttachments[0].texture = color;
	check.colorAttachments[0].resolveTexture = resolved;
	check.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	check.colorAttachments[0].storeAction = Indium::StoreAction::MultisampleResolve;
	check.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
	check.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
	check.depthAttachment->texture = depth;
	check.depthAttachment->loadAction = Indium::LoadAction::Load;
	check.depthAttachment->storeAction = Indium::StoreAction::Store;
	auto post = run.pipeline("vsPlain", "fsMaskPost", 1, Indium::PixelFormat::Depth32Float,
		Indium::PixelFormat::Invalid, 4);
	run.encode(check, post, [&](auto& encoder) {
		encoder.setDepthStencilState(depthState(run.device, Indium::CompareFunction::Equal, false));
		run.fullScreen(encoder, red);
	});
	report(run.solid(resolved, 43, 0, 0, 128, side, side, 0, 2),
		run.version + " post-depth sample mask sees only the samples that passed the early depth test");
}

void testLayers(Run& run, Indium::TextureType type, size_t layers, const char* label) {
	std::shared_ptr<Indium::Texture> target;
	if (type == Indium::TextureType::eCube) {
		auto descriptor = Indium::TextureDescriptor::textureCubeDescriptor(Indium::PixelFormat::RGBA8Unorm, side, false);
		descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		target = run.device->newTexture(descriptor);
	} else {
		target = run.colorTarget(side, side, type, layers);
	}
	auto pass = run.colorPass(target);
	pass.renderTargetArrayLength = 3;
	auto state = run.pipeline("vsLayer", "fsColor");
	run.encode(pass, state, [&](auto& encoder) {
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3, 3);
	});
	bool colors = run.solid(target, 255, 0, 0, 255, side, side, 0)
		&& run.solid(target, 0, 255, 0, 255, side, side, 1)
		&& run.solid(target, 0, 0, 255, 255, side, side, 2);
	report(colors, run.version + " vertex layer output renders three instances to " + label);

	auto inputState = run.pipeline("vsLayer", "fsLayerIn");
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	run.encode(pass, inputState, [&](auto& encoder) {
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3, 3);
	});
	bool inputs = true;
	for (size_t layer = 0; layer < 3; ++layer) {
		auto got = run.pixels(target, side, side, layer);
		for (size_t pixel = 0; pixel < side * side; ++pixel) {
			inputs = inputs && got[pixel * 4] == layer && got[pixel * 4 + 3] == 255;
		}
	}
	report(inputs, run.version + " fragment stage-in reads layer without changing varying pairing");
}

void testLayerInputsAndUShort(Run& run) {
	auto target = run.colorTarget(side, side, Indium::TextureType::e2DArray, 3);
	auto pass = run.colorPass(target);
	pass.renderTargetArrayLength = 3;
	auto ushortLayer = run.pipeline("vsLayerUShort", "fsLayerArg");
	run.encode(pass, ushortLayer, [&](auto& encoder) {
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3, 3);
	});
	bool values = run.solid(target, 0, 0, 0, 255, side, side, 0)
		&& run.solid(target, 1, 0, 0, 255, side, side, 1)
		&& run.solid(target, 2, 0, 0, 255, side, side, 2);
	report(values, run.version + " ushort layer output and direct fragment layer input agree");

	auto ordinary = run.colorTarget();
	auto ordinaryPass = run.colorPass(ordinary);
	auto noWriter = run.pipeline("vsPlain", "fsLayerArg");
	Color unused { 1, 1, 1, 1 };
	run.encode(ordinaryPass, noWriter, [&](auto& encoder) { run.fullScreen(encoder, unused); });
	auto got = run.pixels(ordinary);
	bool drawn = true;
	for (size_t pixel = 0; pixel < side * side; ++pixel) drawn = drawn && got[pixel * 4 + 3] == 255;
	report(drawn, run.version + " a fragment layer input without a vertex writer makes a pipeline and draws");
}

void testViewports(Run& run) {
	constexpr size_t width = 12, height = 4;
	auto target = run.colorTarget(width, height);
	auto pass = run.colorPass(target);
	auto state = run.pipeline("vsViewport", "fsColor");
	std::vector<Indium::Viewport> viewports;
	std::vector<Indium::ScissorRect> scissors;
	for (size_t i = 0; i < 3; ++i) {
		viewports.push_back(Indium::Viewport { double(i * 4), 0, 4, 4, 0, 1 });
		Indium::ScissorRect scissor {};
		scissor.x = i * 4;
		scissor.y = 0;
		scissor.width = 4;
		scissor.height = 4;
		scissors.push_back(scissor);
	}
	run.encode(pass, state, [&](auto& encoder) {
		encoder.setViewports(viewports);
		encoder.setScissorRects(scissors);
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3, 3);
	});
	auto got = run.pixels(target, width, height);
	bool stripes = true;
	const uint8_t expected[3][4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 } };
	for (size_t y = 0; y < height; ++y) {
		for (size_t x = 0; x < width; ++x) {
			for (size_t c = 0; c < 4; ++c) stripes = stripes && got[(y * width + x) * 4 + c] == expected[x / 4][c];
		}
	}
	report(stripes, run.version + " vertex viewport output selects three viewports and scissors");
}

void testClipDistance(Run& run, const char* vertex, size_t expectedCovered) {
	auto target = run.colorTarget();
	auto pass = run.colorPass(target);
	auto state = run.pipeline(vertex, "fsColor");
	Color red { 1, 0, 0, 1 };
	run.encode(pass, state, [&](auto& encoder) { run.fullScreen(encoder, red); });
	auto got = run.pixels(target);
	size_t covered = 0;
	for (size_t i = 0; i < side * side; ++i) covered += got[i * 4] == 255;
	report(covered == expectedCovered, run.version + " " + vertex + " clips the expected pixels (got " + std::to_string(covered) + ")");
}

bool constantBaseChannels(Run& run, const std::shared_ptr<Indium::Texture>& target, uint8_t baseVertex,
	uint8_t baseInstance, uint8_t instanceId) {
	auto got = run.pixels(target);
	for (size_t i = 0; i < side * side; ++i) {
		if (got[i * 4] != baseVertex || got[i * 4 + 1] != baseInstance || got[i * 4 + 3] != instanceId) return false;
	}
	return true;
}

void testBaseVertexAndInstance(Run& run) {
	auto target = run.colorTarget();
	auto pass = run.colorPass(target);
	auto state = run.pipeline("vsBase", "fsColor");
	auto draw = [&](const std::function<void(Indium::RenderCommandEncoder&)>& body, uint8_t baseVertex,
		uint8_t baseInstance, const char* what) {
		run.encode(pass, state, body);
		report(constantBaseChannels(run, target, baseVertex, baseInstance, baseInstance), run.version + " " + what);
	};
	draw([&](auto& encoder) {
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 5, 3, 1, 7);
	}, 5, 7, "direct draw preserves base vertex, base instance, vertex id and instance id");

	const uint16_t indices[3] = { 0, 1, 2 };
	auto indexBuffer = run.device->newBuffer(indices, sizeof(indices), Indium::ResourceOptions::StorageModeShared);
	draw([&](auto& encoder) {
		encoder.drawIndexedPrimitives(Indium::PrimitiveType::Triangle, 3, Indium::IndexType::UInt16,
			indexBuffer, 0, 1, 5, 9);
	}, 5, 9, "indexed draw preserves base vertex and base instance");

	const uint32_t directArguments[4] = { 3, 1, 5, 11 };
	auto directBuffer = run.device->newBuffer(directArguments, sizeof(directArguments), Indium::ResourceOptions::StorageModeShared);
	draw([&](auto& encoder) {
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, directBuffer, 0);
	}, 5, 11, "indirect draw preserves base vertex and base instance");

	const int32_t indexedArguments[5] = { 3, 1, 0, 5, 13 };
	auto indexedBuffer = run.device->newBuffer(indexedArguments, sizeof(indexedArguments), Indium::ResourceOptions::StorageModeShared);
	draw([&](auto& encoder) {
		encoder.drawIndexedPrimitives(Indium::PrimitiveType::Triangle, Indium::IndexType::UInt16,
			indexBuffer, 0, indexedBuffer, 0);
	}, 5, 13, "indirect indexed draw preserves base vertex and base instance");

	auto ushortState = run.pipeline("vsBaseUShort", "fsColor");
	run.encode(pass, ushortState, [&](auto& encoder) {
		encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 5, 3, 1, 15);
	});
	report(constantBaseChannels(run, target, 5, 15, 0), run.version + " ushort base vertex and base instance are converted without changing the draw");
}

void testAllOutputs(Run& run) {
	auto color0 = run.colorTarget();
	auto color1 = run.colorTarget();
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float_Stencil8, side, side, false);
	descriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
	descriptor.usage = Indium::TextureUsage::RenderTarget;
	auto depthStencil = run.device->newTexture(descriptor);
	Indium::RenderPassDescriptor pass {};
	pass.colorAttachments.resize(2);
	pass.colorAttachments[0].texture = color0;
	pass.colorAttachments[1].texture = color1;
	for (auto& attachment: pass.colorAttachments) {
		attachment.loadAction = Indium::LoadAction::Clear;
		attachment.storeAction = Indium::StoreAction::Store;
		attachment.clearColor = Indium::ClearColor(0, 0, 0, 0);
	}
	pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
	pass.depthAttachment->texture = depthStencil;
	pass.depthAttachment->loadAction = Indium::LoadAction::Clear;
	pass.depthAttachment->storeAction = Indium::StoreAction::Store;
	pass.depthAttachment->clearDepth = 1;
	pass.stencilAttachment = Indium::RenderPassStencilAttachmentDescriptor {};
	pass.stencilAttachment->texture = depthStencil;
	pass.stencilAttachment->loadAction = Indium::LoadAction::Clear;
	pass.stencilAttachment->storeAction = Indium::StoreAction::Store;
	pass.stencilAttachment->clearStencil = 0;
	auto state = run.pipeline("vsPlain", "fsAllOut", 2, Indium::PixelFormat::Depth32Float_Stencil8,
		Indium::PixelFormat::Depth32Float_Stencil8);
	Color input { 0.25f, 0.5f, 0.75f, 1 };
	run.encode(pass, state, [&](auto& encoder) {
		Indium::StencilDescriptor stencil {};
		stencil.depthStencilPassOperation = Indium::StencilOperation::Replace;
		Indium::DepthStencilDescriptor both {};
		both.depthCompareFunction = Indium::CompareFunction::Always;
		both.depthWriteEnabled = true;
		both.frontFaceStencil = stencil;
		both.backFaceStencil = stencil;
		encoder.setDepthStencilState(run.device->newDepthStencilState(both));
		run.fullScreen(encoder, input);
	});
	report(run.solid(color0, 64, 128, 191, 255, side, side, 0, 1), run.version + " fsAllOut color zero keeps attachment zero");
	report(run.solid(color1, 128, 64, 191, 255, side, side, 0, 1), run.version + " fsAllOut color one keeps attachment one despite intervening special outputs");
	float depth = 0;
	depthStencil->getBytes(Indium::Region::make2D(0, 0, 1, 1), 0, &depth, sizeof(depth));
	report(depth == 0.75f, run.version + " fsAllOut writes depth");

	Indium::RenderPassDescriptor verify = run.colorPass(color0);
	verify.stencilAttachment = Indium::RenderPassStencilAttachmentDescriptor {};
	verify.stencilAttachment->texture = depthStencil;
	verify.stencilAttachment->loadAction = Indium::LoadAction::Load;
	verify.stencilAttachment->storeAction = Indium::StoreAction::Store;
	auto verifyState = run.pipeline("vsPlain", "fsColor", 1, Indium::PixelFormat::Invalid,
		Indium::PixelFormat::Depth32Float_Stencil8);
	Color green { 0, 1, 0, 1 };
	run.encode(verify, verifyState, [&](auto& encoder) {
		encoder.setDepthStencilState(stencilState(run.device, Indium::CompareFunction::Equal, Indium::StencilOperation::Keep, false));
		encoder.setStencilReferenceValue(7);
		run.fullScreen(encoder, green);
	});
	report(run.solid(color0, 0, 255, 0), run.version + " fsAllOut writes stencil seven");

	auto dropped = run.colorPass(color0);
	auto droppedState = run.pipeline("vsPlain", "fsAllOut");
	run.encode(dropped, droppedState, [&](auto& encoder) { run.fullScreen(encoder, input); });
	report(run.solid(color0, 64, 128, 191, 255, side, side, 0, 1),
		run.version + " fsAllOut drops unmatched color, depth and stencil outputs");
}

enum class MissingFeature {
	StencilExport,
	Layer,
	ViewportIndex,
	MultiViewport,
	ClipDistance,
	SampleRateShading,
	PrimitiveId,
	DrawParameters,
	PostDepthCoverage,
};

MissingFeature missingFeature;
PFN_vkGetPhysicalDeviceFeatures2 originalGetFeatures2 = nullptr;
PFN_vkEnumerateDeviceExtensionProperties originalEnumerateExtensions = nullptr;

VKAPI_ATTR void VKAPI_CALL getFeaturesWithoutOne(VkPhysicalDevice physicalDevice, VkPhysicalDeviceFeatures2* features) {
	originalGetFeatures2(physicalDevice, features);
	switch (missingFeature) {
		case MissingFeature::MultiViewport: features->features.multiViewport = VK_FALSE; break;
		case MissingFeature::ClipDistance: features->features.shaderClipDistance = VK_FALSE; break;
		case MissingFeature::SampleRateShading: features->features.sampleRateShading = VK_FALSE; break;
		case MissingFeature::PrimitiveId: features->features.geometryShader = VK_FALSE; break;
		default: break;
	}
	for (auto* next = reinterpret_cast<VkBaseOutStructure*>(features->pNext); next; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES
			&& missingFeature == MissingFeature::DrawParameters) {
			reinterpret_cast<VkPhysicalDeviceVulkan11Features*>(next)->shaderDrawParameters = VK_FALSE;
		}
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
			auto* features12 = reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(next);
			if (missingFeature == MissingFeature::Layer) features12->shaderOutputLayer = VK_FALSE;
			if (missingFeature == MissingFeature::ViewportIndex) features12->shaderOutputViewportIndex = VK_FALSE;
		}
	}
}

const char* omittedExtension() {
	if (missingFeature == MissingFeature::StencilExport) return VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME;
	if (missingFeature == MissingFeature::PostDepthCoverage) return VK_EXT_POST_DEPTH_COVERAGE_EXTENSION_NAME;
	return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL enumerateWithoutOne(VkPhysicalDevice physicalDevice, const char* layer,
	uint32_t* count, VkExtensionProperties* properties) {
	uint32_t available = 0;
	originalEnumerateExtensions(physicalDevice, layer, &available, nullptr);
	std::vector<VkExtensionProperties> all(available);
	originalEnumerateExtensions(physicalDevice, layer, &available, all.data());
	all.resize(available);
	std::vector<VkExtensionProperties> kept;
	for (const auto& extension: all) {
		if (std::strcmp(extension.extensionName, omittedExtension()) != 0) kept.push_back(extension);
	}
	if (!properties) {
		*count = kept.size();
		return VK_SUCCESS;
	}
	uint32_t written = std::min<uint32_t>(*count, kept.size());
	std::copy(kept.begin(), kept.begin() + written, properties);
	*count = written;
	return written < kept.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

struct MissingCase {
	MissingFeature feature;
	const char* vertex;
	const char* fragment;
	const char* errorPart;
	const char* label;
	bool multisample;
};

void testMissingFeatures(VkPhysicalDevice physicalDevice) {
	if (!Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.resolve()
		|| !Indium::DynamicVK::vkEnumerateDeviceExtensionProperties.resolve()) {
		report(false, "Vulkan feature query hooks resolve");
		return;
	}
	originalGetFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.pointer);
	originalEnumerateExtensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
		Indium::DynamicVK::vkEnumerateDeviceExtensionProperties.pointer);
	const MissingCase cases[] = {
		{ MissingFeature::StencilExport, "vsPlain", "fsStencil", "stencil reference", "stencil export", false },
		{ MissingFeature::Layer, "vsLayer", "fsColor", "shaderOutputLayer", "layered vertex output", false },
		{ MissingFeature::ViewportIndex, "vsViewport", "fsColor", "shaderOutputViewportIndex", "viewport vertex output", false },
		{ MissingFeature::MultiViewport, "vsViewport", "fsColor", "multiViewport", "multiple viewports", false },
		{ MissingFeature::ClipDistance, "vsClipOne", "fsColor", "shaderClipDistance", "clip distance", false },
		{ MissingFeature::SampleRateShading, "vsPlain", "fsSample", "sampleRateShading", "per-sample shading", true },
		{ MissingFeature::PrimitiveId, "vsPlain", "fsPrimitive", "geometryShader", "primitive id", false },
		{ MissingFeature::DrawParameters, "vsBase", "fsColor", "shaderDrawParameters", "draw parameters", false },
		{ MissingFeature::PostDepthCoverage, "vsPlain", "fsMaskPost", "VK_EXT_post_depth_coverage", "post-depth coverage", true },
	};

	for (const auto& test: cases) {
		missingFeature = test.feature;
		bool extension = omittedExtension() != nullptr;
		if (extension) {
			Indium::DynamicVK::vkEnumerateDeviceExtensionProperties.pointer = reinterpret_cast<void*>(enumerateWithoutOne);
		} else {
			Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.pointer = reinterpret_cast<void*>(getFeaturesWithoutOne);
		}
		auto device = std::make_shared<Indium::PrivateDevice>(physicalDevice);
		Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.pointer = reinterpret_cast<void*>(originalGetFeatures2);
		Indium::DynamicVK::vkEnumerateDeviceExtensionProperties.pointer = reinterpret_cast<void*>(originalEnumerateExtensions);
		auto queue = device->newCommandQueue();
		std::string libraryError;
		auto library = device->newLibrary(stage_io_2_3_metallib, stage_io_2_3_metallib_len, &libraryError);
		std::shared_ptr<Indium::RenderPipelineState> ordinary;
		std::string featureError;
		if (library) {
			try {
				Indium::RenderPipelineDescriptor descriptor {};
				descriptor.vertexFunction = library->newFunction("vsPlain");
				descriptor.fragmentFunction = library->newFunction("fsColor");
				descriptor.colorAttachments.resize(1);
				descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
				ordinary = device->newRenderPipelineState(descriptor);
				descriptor.vertexFunction = library->newFunction(test.vertex);
				descriptor.fragmentFunction = library->newFunction(test.fragment);
				descriptor.rasterSampleCount = test.multisample ? 4 : 1;
				(void)device->newRenderPipelineState(descriptor);
			} catch (const std::exception& exception) {
				featureError = exception.what();
			}
		}
		report(library && ordinary && featureError.find(test.errorPart) != std::string::npos,
			std::string("a device without ") + test.label + " accepts other functions and refuses the affected one by feature"
			+ (featureError.empty() ? "" : ": " + featureError));
		queue.reset();
		library.reset();
		ordinary.reset();
		device.reset();
	}
}

} // namespace

int main(int argc, char** argv) {
	bool validation = argc == 2 && std::strcmp(argv[1], "--validation") == 0;
	Indium::init(nullptr, 0, validation);
	auto device = Indium::createSystemDefaultDevice();
	if (!device) {
		std::printf("SKIP no device\n");
		Indium::finit();
		return 0;
	}
	std::atomic<bool> polling { true };
	std::thread poller([&] { while (polling) device->pollEvents(UINT64_MAX); });
	auto queue = device->newCommandQueue();

	struct Fixture { const unsigned char* bytes; size_t length; const char* version; };
	for (const auto& fixture: {
		Fixture { stage_io_2_3_metallib, stage_io_2_3_metallib_len, "AIR 2.3" },
		Fixture { stage_io_3_1_metallib, stage_io_3_1_metallib_len, "AIR 3.1" },
	}) {
		try {
			std::string error;
			auto library = device->newLibrary(fixture.bytes, fixture.length, &error);
			report(library != nullptr, std::string(fixture.version) + " library translates" + (error.empty() ? "" : ": " + error));
			if (!library) continue;
			Run run { device, queue, library, fixture.version };
			testDepth(run, "fsDepthAny", 0.25f);
			testDepth(run, "fsDepthLess", 0.375f);
			testDepth(run, "fsDepthGreater", 0.625f);
			testOnlyDepthAndDroppedOutputs(run);
			try {
				testStencil(run);
			} catch (const std::exception& exception) {
				if (std::string(exception.what()).find("VK_EXT_shader_stencil_export") != std::string::npos) {
					std::printf("SKIP %s shader stencil value: %s\n", run.version.c_str(), exception.what());
				} else {
					throw;
				}
			}
			testFragmentInputs(run);
			try {
				testPostDepthCoverage(run);
			} catch (const std::exception& exception) {
				if (std::string(exception.what()).find("VK_EXT_post_depth_coverage") != std::string::npos) {
					std::printf("SKIP %s post-depth coverage depth-test case: %s\n", run.version.c_str(), exception.what());
				} else {
					throw;
				}
			}
			testLayers(run, Indium::TextureType::e2DArray, 3, "an array texture");
			testLayers(run, Indium::TextureType::eCube, 6, "a cube texture");
			testLayerInputsAndUShort(run);
			testViewports(run);
			testClipDistance(run, "vsClipOne", 32);
			testClipDistance(run, "vsClipThree", 16);
			testBaseVertexAndInstance(run);
			try {
				testAllOutputs(run);
			} catch (const std::exception& exception) {
				if (std::string(exception.what()).find("VK_EXT_shader_stencil_export") != std::string::npos) {
					std::printf("SKIP %s all outputs of a fragment function together: %s\n", run.version.c_str(), exception.what());
				} else {
					throw;
				}
			}
		} catch (const std::exception& exception) {
			report(false, std::string(fixture.version) + " exception: " + exception.what());
		}
	}
	auto privateDevice = std::dynamic_pointer_cast<Indium::PrivateDevice>(device);
	if (privateDevice) {
		testMissingFeatures(privateDevice->physicalDevice());
	} else {
		report(false, "the system device exposes its physical device for feature simulation");
	}

	polling = false;
	device->wakeupEventLoop();
	poller.join();
	device.reset();
	Indium::finit();
	std::printf("RESULT failures=%u\n", failures);
	return failures ? 1 : 0;
}
