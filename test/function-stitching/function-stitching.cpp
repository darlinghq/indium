// Copyright (C) 2026 Lubos Dolezel

#include "settings.h"
#include "stitch_3_0.h"
#include "stitch_3_2.h"

#include <indium/function-stitching.hpp>
#include <indium/indium.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>

namespace {
	using namespace Indium;
	unsigned failures = 0;

	void check(bool pass, const std::string& message) {
		std::printf("%s %s\n", pass ? "PASS" : "FAIL", message.c_str());
		failures += !pass;
	}

	void exercise(const std::shared_ptr<Device>& device, const unsigned char* bytes, size_t length) {
		std::string error;
		auto library = device->newLibrary(bytes, length, &error);
		if (!library) throw std::runtime_error(error);
		auto settingsLibrary = device->newLibrary(settings, settings_len, &error);
		if (!settingsLibrary) throw std::runtime_error(error);
		std::vector<std::shared_ptr<Function>> functions;
		for (auto name: { "add2", "scale2", "store", "load", "withSettings", "twice" }) {
			auto function = library->newFunction(name);
			if (!function) throw std::runtime_error(std::string("Missing fixture function ") + name);
			functions.push_back(function);
		}

		const StitchingInput in0 { 0 }, in1 { 1 };
		const StitchingResult call0 { 0 }, call1 { 1 }, call3 { 3 };
		const StitchingGraph combined { "combined", {
			{ "add2", { call1, in1 }, {} }, { "scale2", { in0, in1 }, {} }
		}, 0, true };
		const StitchingGraph reused { "reused", {
			{ "scale2", { in0, in1 }, {} }, { "add2", { call0, call0 }, {} }
		}, 1 };
		const StitchingGraph work { "work", {
			{ "load", { in0, in1 }, {} },
			{ "scale2", { call0, call0 }, {} },
			{ "store", { in0, in1, call1 }, { 3 } },
			{ "store", { in0, in1, call0 }, {} }
		}, {} };
		const StitchingGraph configured { "configured", { { "withSettings", { in0, in1 }, {} } }, 0 };
		const StitchingGraph once { "once", {
			{ "load", { in0, in1 }, {} },
			{ "scale2", { call0, call0 }, {} },
			{ "store", { in0, in1, call1 }, {} },
			{ "add2", { call0, call0 }, { 2 } },
			{ "store", { in0, in1, call3 }, {} }
		}, {} };
		auto stitched = newStitchedLibrary(device, functions, { combined, reused, work, configured, once }, &error);
		if (!stitched) throw std::runtime_error(error);
		check(stitched->functionNames().size() == 5, "each graph is listed once");
		for (auto name: { "combined", "reused", "work", "configured", "once" }) {
			auto function = stitched->newFunction(name);
			check(function && function->functionType() == FunctionType::Visible, std::string(name) + " is visible");
		}

		auto reject = [&](std::vector<StitchingGraph> graphs, const char* message) {
			std::string reason;
			auto invalid = newStitchedLibrary(device, functions, graphs, &reason);
			check(!invalid && reason.find(message) != std::string::npos, reason);
		};
		reject({ combined, combined }, "Duplicate graph name combined");
		reject({ { "unknown", { { "missing", {}, {} } }, 0 } }, "Unknown function missing");
		reject({ { "sparse", { { "twice", { in1 }, {} }, { "twice", { in1 }, {} } }, 0 } }, "Missing argument index 0");
		reject({ { "cycle", { { "add2", { call0, in0 }, {} } }, 0 } }, "Cycle");
		reject({ { "count", { { "add2", { in0 }, {} } }, 0 } }, "takes 2 arguments, got 1");
		reject({ { "outside", { { "twice", { in0 }, { 1 } } }, 0 } }, "outside the graph");
		reject({ { "mismatch", { { "twice", { in0 }, {} }, { "add2", { call0, in1 }, {} } }, 1 } },
			"Graph mismatch: add2 argument 0 expects float, got int");

		for (auto name: { "tint", "mix4", "fromTexture" }) functions.push_back(library->newFunction(name));
		auto typed = newStitchedLibrary(device, functions, {
			{ "colorMix", { { "mix4", { in0, in1, StitchingInput { 2 } }, {} } }, 0 },
			{ "halfTint", { { "tint", { in0, in1 }, {} } }, 0 },
			{ "sample", { { "fromTexture", { in0, in1, StitchingInput { 2 } }, {} } }, 0 },
		}, &error);
		check(typed != nullptr, typed ? "vector, half, texture and sampler signatures are accepted" : error);


		auto queue = device->newCommandQueue();
		auto run = [&](const std::shared_ptr<Library>& entryLibrary, const char* kernel,
			const std::vector<std::shared_ptr<Function>>& linked,
			const std::vector<std::shared_ptr<Buffer>>& buffers, size_t outputIndex,
			const std::array<float, 4>& expected, bool privateFunction = false, bool table = false) {
			ComputePipelineDescriptor descriptor {};
			descriptor.computeFunction = entryLibrary->newFunction(kernel);
			descriptor.linkedFunctions = std::make_shared<LinkedFunctions>();
			if (privateFunction) descriptor.linkedFunctions->privateFunctions = linked;
			else descriptor.linkedFunctions->functions = linked;
			auto pipeline = device->newComputePipelineState(descriptor, PipelineOption::None, nullptr);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->computeCommandEncoder();
			encoder->setComputePipelineState(pipeline);
			for (size_t i = 0; i < buffers.size(); ++i) encoder->setBuffer(buffers[i], 0, i);
			std::shared_ptr<VisibleFunctionTable> visible;
			if (table) {
				visible = pipeline->newVisibleFunctionTable({ linked.size() });
				for (size_t i = 0; i < linked.size(); ++i) visible->setFunction(pipeline->functionHandle(linked[i]), i);
				encoder->setBuffer(visible->buffer(), 0, 2);
			}
			encoder->dispatchThreadgroups({ expected.size(), 1, 1 }, { 1, 1, 1 });
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			std::array<float, 4> actual;
			std::memcpy(actual.data(), buffers[outputIndex]->contents(), sizeof(actual));
			check(actual == expected, std::string(kernel) + " returns the graph's result");
		};

		const std::array<float, 4> values { 2, 3, 4, 5 };
		auto input = device->newBuffer(values.data(), sizeof(values), ResourceOptions::StorageModeShared);
		auto output = device->newBuffer(sizeof(values), ResourceOptions::StorageModeShared);
		run(library, "callCombined", { stitched->newFunction("combined") }, { input, output }, 1, { 0, 4, 10, 18 });
		run(library, "callWork", { stitched->newFunction("work") }, { input }, 0, { 4, 9, 16, 25 }, true);
		std::memcpy(input->contents(), values.data(), sizeof(values));
		run(library, "callTable", { stitched->newFunction("reused"), library->newFunction("subtract2") },
			{ input, output }, 1, { 0, 2, 16, 2 }, false, true);
		// A second load at the final use would see the preceding store's new value.
		auto onceLibrary = newStitchedLibrary(device, functions, { { "work", once.nodes, {} } }, &error);
		if (!onceLibrary) throw std::runtime_error(error);
		run(library, "callWork", { onceLibrary->newFunction("work") }, { input }, 0, { 4, 6, 8, 10 });

		const struct { float scale; uint32_t offset; } configuration { 3, 7 };
		auto settingsBuffer = device->newBuffer(&configuration, sizeof(configuration), ResourceOptions::StorageModeShared);
		run(settingsLibrary, "callSettings", { stitched->newFunction("configured") }, { output, settingsBuffer }, 0,
			{ 7, 10, 13, 16 });

		for (bool privateFunction: { false, true }) {
			RenderPipelineDescriptor descriptor;
			descriptor.vertexFunction = settingsLibrary->newFunction("cover");
			descriptor.fragmentFunction = settingsLibrary->newFunction("stitchedColor");
			descriptor.fragmentLinkedFunctions = std::make_shared<LinkedFunctions>();
			auto combinedFunction = stitched->newFunction("combined");
			if (privateFunction) descriptor.fragmentLinkedFunctions->privateFunctions.push_back(combinedFunction);
			else descriptor.fragmentLinkedFunctions->functions.push_back(combinedFunction);
			descriptor.colorAttachments.emplace_back();
			descriptor.colorAttachments[0].pixelFormat = PixelFormat::RGBA8Unorm;
			auto pipeline = device->newRenderPipelineState(descriptor);
			auto texture = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, 1, 1, false);
			texture.usage = TextureUsage::RenderTarget;
			auto target = device->newTexture(texture);
			RenderPassDescriptor pass;
			pass.colorAttachments.emplace_back();
			pass.colorAttachments[0].texture = target;
			pass.colorAttachments[0].loadAction = LoadAction::Clear;
			pass.colorAttachments[0].storeAction = StoreAction::Store;
			auto command = queue->commandBuffer();
			auto render = command->renderCommandEncoder(pass);
			render->setRenderPipelineState(pipeline);
			render->drawPrimitives(PrimitiveType::Triangle, 0, 3, 1);
			render->endEncoding();
			command->commit();
			command->waitUntilCompleted();
			std::array<uint8_t, 4> color {};
			target->getBytes(Region::make2D(0, 0, 1, 1), 0, color.data(), color.size());
			check(color == std::array<uint8_t, 4> { 64, 0, 0, 255 },
				privateFunction ? "the fragment calls a private stitched function" : "the fragment calls a linked stitched function");
		}
	}
}

int main() {
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	if (device) {
		std::atomic<bool> polling { true };
		std::thread poller([&] { while (polling) device->pollEvents(100000000); });
		for (const auto& fixture: { std::make_pair(stitch_3_0, stitch_3_0_len), std::make_pair(stitch_3_2, stitch_3_2_len) }) {
			try {
				exercise(device, fixture.first, fixture.second);
			} catch (const std::exception& exception) {
				check(false, exception.what());
			}
		}
		polling = false;
		poller.join();
		device.reset();
	} else {
		std::puts("SKIP no Vulkan device");
	}
	Indium::finit();
	return failures != 0;
}
