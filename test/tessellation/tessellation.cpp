// Copyright (C) 2026 Lubos Dolezel

#include "tess-mslc.h"
#include "tess.h"

#include <indium/indium.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t targetSize = 32;
unsigned failures = 0;

void report(bool success, const std::string& message) {
	std::printf("%s %s\n", success ? "PASS" : "FAIL", message.c_str());
	failures += !success;
}

Indium::LibraryReflection mslcReflection() {
	Indium::LibraryReflection result;
	auto& tri = result.functions["triPatch"];
	tri.functionType = Indium::FunctionType::PostTessellationVertex;
	tri.patchType = Indium::PatchType::Triangle;
	tri.patchControlPointCount = 3;
	tri.patchIDPatchLocation = 3;
	tri.instanceIDPatchLocation = 4;
	tri.stageInterface.push_back({ "color", "float4", 0 });
	auto& quad = result.functions["quadPatch"];
	quad.functionType = Indium::FunctionType::PostTessellationVertex;
	quad.patchType = Indium::PatchType::Quad;
	quad.patchControlPointCount = 4;
	quad.stageInterface.push_back({ "color", "float4", 0 });
	auto& freeQuad = result.functions["quadFree"];
	freeQuad.functionType = Indium::FunctionType::PostTessellationVertex;
	freeQuad.patchType = Indium::PatchType::Quad;
	freeQuad.patchIDPatchLocation = 0;
	freeQuad.stageInterface.push_back({ "color", "float4", 0 });
	Indium::BindingDescriptor offsetBinding;
	offsetBinding.index = 0;
	offsetBinding.type = Indium::BindingType::Buffer;
	offsetBinding.addressBlockMember = 0;
	freeQuad.bindings.push_back(offsetBinding);
	auto& shade = result.functions["shade"];
	shade.functionType = Indium::FunctionType::Fragment;
	shade.stageInterface.push_back({ "color", "float4", 0 });
	for (const char* name: { "triFactors", "quadFactors" }) {
		auto& kernel = result.functions[name];
		kernel.functionType = Indium::FunctionType::Kernel;
		for (size_t index = 0; index < 2; ++index) {
			Indium::BindingDescriptor binding;
			binding.index = index;
			binding.type = Indium::BindingType::Buffer;
			binding.addressBlockMember = index;
			kernel.bindings.push_back(binding);
		}
	}
	return result;
}

struct ControlPoint {
	float position[4];
	float uv[2];
};

struct Result {
	std::vector<uint32_t> pixels;
	size_t colored = 0;
	size_t red = 0;
};

struct Context {
	std::shared_ptr<Indium::Device> device;
	std::shared_ptr<Indium::CommandQueue> queue;
	std::shared_ptr<Indium::Texture> target;
	std::shared_ptr<Indium::Library> library;
	std::string producer;
};

Indium::VertexDescriptor triangleVertexDescriptor() {
	Indium::VertexDescriptor vertex;
	vertex.attributes[0] = { Indium::VertexFormat::Float4, 0, 0 };
	vertex.attributes[1] = { Indium::VertexFormat::Float2, 16, 0 };
	vertex.attributes[2] = { Indium::VertexFormat::Float4, 0, 1 };
	vertex.layouts[0] = { sizeof(ControlPoint), Indium::VertexStepFunction::PerPatchControlPoint, 1 };
	vertex.layouts[1] = { 4 * sizeof(float), Indium::VertexStepFunction::PerPatch, 1 };
	return vertex;
}

std::shared_ptr<Indium::RenderPipelineState> makePipeline(Context& context, const char* function,
	Indium::TessellationPartitionMode partition, Indium::Winding winding,
	bool scale = false, Indium::TessellationControlPointIndexType indexType = Indium::TessellationControlPointIndexType::None) {
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = context.library->newFunction(function);
	descriptor.fragmentFunction = context.library->newFunction("shade");
	descriptor.vertexDescriptor = triangleVertexDescriptor();
	descriptor.colorAttachments.emplace_back();
	descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	descriptor.tessellationPartitionMode = partition;
	descriptor.tessellationOutputWindingOrder = winding;
	descriptor.tessellationFactorScaleEnabled = scale;
	descriptor.tessellationControlPointIndexType = indexType;
	descriptor.tessellationFactorStepFunction = Indium::TessellationFactorStepFunction::PerPatch;
	return context.device->newRenderPipelineState(descriptor);
}

Indium::RenderPassDescriptor passFor(Context& context) {
	Indium::RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments[0].texture = context.target;
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
	pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
	return pass;
}

Result read(Context& context) {
	Result result;
	result.pixels.resize(targetSize * targetSize);
	context.target->getBytes(Indium::Region::make2D(0, 0, targetSize, targetSize), 0,
		result.pixels.data(), targetSize * sizeof(uint32_t));
	for (uint32_t pixel: result.pixels) {
		result.colored += pixel != 0;
		result.red += pixel == 0xff0000ffu;
	}
	return result;
}

std::array<uint16_t, 6> quadFactors(uint16_t value) {
	return { value, value, value, value, value, value };
}

std::array<uint16_t, 4> triangleFactors(float value) {
	uint16_t half = 0;
	if (value == 1) half = 0x3c00;
	else if (value == 2) half = 0x4000;
	else if (value == 3) half = 0x4200;
	else if (value == 4) half = 0x4400;
	else if (value < 0) half = 0xbc00;
	else if (std::isnan(value)) half = 0x7e00;
	return { half, half, half, half };
}

Result triangleDraw(Context& context, const std::shared_ptr<Indium::RenderPipelineState>& pipeline,
	float factor, bool indirect = false, bool lines = false, float scale = 1,
	Indium::CullMode cull = Indium::CullMode::None, Indium::Winding front = Indium::Winding::Clockwise) {
	const ControlPoint points[] {
		{ { -3, -3, 0, 1 }, { 0, 0 } }, { { -2, -3, 0, 1 }, { 0, 0 } }, { { -3, -2, 0, 1 }, { 0, 0 } },
		{ { -1, -1, 0, 1 }, { 0, 0 } }, { { 1, -1, 0, 1 }, { 1, 0 } }, { { 0, 1, 0, 1 }, { .5f, 1 } },
	};
	const float tint[] { 0, 0, 0, 1, 0, 0, 0, 1 };
	auto factorRecords = std::array<uint16_t, 8> {};
	auto selected = triangleFactors(factor);
	std::copy(selected.begin(), selected.end(), factorRecords.begin() + 4);
	const uint32_t arguments[] { 1, 1, 1, 0 };
	auto pointBuffer = context.device->newBuffer(points, sizeof(points), Indium::ResourceOptions::StorageModeShared);
	auto tintBuffer = context.device->newBuffer(tint, sizeof(tint), Indium::ResourceOptions::StorageModeShared);
	auto factorBuffer = context.device->newBuffer(factorRecords.data(), sizeof(factorRecords), Indium::ResourceOptions::StorageModeShared);
	auto indirectBuffer = context.device->newBuffer(arguments, sizeof(arguments), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = context.queue->commandBuffer();
	auto encoder = commandBuffer->renderCommandEncoder(passFor(context));
	encoder->setRenderPipelineState(pipeline);
	encoder->setVertexBuffer(pointBuffer, 0, 0);
	encoder->setVertexBuffer(tintBuffer, 0, 1);
	encoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
	encoder->setTessellationFactorScale(scale);
	encoder->setTriangleFillMode(lines ? Indium::TriangleFillMode::Lines : Indium::TriangleFillMode::Fill);
	encoder->setCullMode(cull);
	encoder->setFrontFacingWinding(front);
	if (indirect) encoder->drawPatches(3, nullptr, 0, indirectBuffer, 0);
	else encoder->drawPatches(3, 1, 1, nullptr, 0, 1, 0);
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	return read(context);
}

void basicCases(Context& context) {
	auto pipeline = makePipeline(context, "triPatch", Indium::TessellationPartitionMode::Integer, Indium::Winding::Clockwise);
	auto direct = triangleDraw(context, pipeline, 1);
	report(direct.red == targetSize * targetSize / 2, context.producer + ": triangle covers the known half target");
	auto indirect = triangleDraw(context, pipeline, 1, true);
	report(indirect.pixels == direct.pixels, context.producer + ": indirect draw matches direct draw and honors first patch");
	for (float factor: { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN() }) {
		report(triangleDraw(context, pipeline, factor).colored == 0,
			context.producer + ": a non-positive or NaN outer factor drops the patch");
	}
	auto lines1 = triangleDraw(context, pipeline, 1, false, true);
	report(lines1.colored > 0 && lines1.colored < direct.colored,
		context.producer + ": line fill rasterizes only tessellated edges");
	for (auto mode: { Indium::TessellationPartitionMode::Pow2, Indium::TessellationPartitionMode::Integer,
		Indium::TessellationPartitionMode::FractionalOdd, Indium::TessellationPartitionMode::FractionalEven }) {
		for (float factor: { 1.0f, 2.0f, 3.0f, 4.0f }) {
			auto currentPipeline = makePipeline(context, "triPatch", mode, Indium::Winding::Clockwise);
			auto current = triangleDraw(context, currentPipeline, factor, false, true);
				report(current.colored != 0,
				context.producer + ": factors 1 through 4 add domain edges in every partition mode");
		}
	}
	auto scaledPipeline = makePipeline(context, "triPatch", Indium::TessellationPartitionMode::Integer,
		Indium::Winding::Clockwise, true);
	auto unscaledLines = triangleDraw(context, scaledPipeline, 1, false, true, 1);
	auto scaledLines = triangleDraw(context, scaledPipeline, 1, false, true, 2);
	report(scaledLines.colored > unscaledLines.colored, context.producer + ": factor scale changes the generated grid");
	for (auto winding: { Indium::Winding::Clockwise, Indium::Winding::CounterClockwise }) {
		auto windingPipeline = makePipeline(context, "triPatch", Indium::TessellationPartitionMode::Integer, winding);
		auto visible = triangleDraw(context, windingPipeline, 1, false, false, 1, Indium::CullMode::Back, winding);
		auto hidden = triangleDraw(context, windingPipeline, 1, false, false, 1, Indium::CullMode::Back,
			winding == Indium::Winding::Clockwise ? Indium::Winding::CounterClockwise : Indium::Winding::Clockwise);
		report(visible.colored != 0 && hidden.colored == 0,
			context.producer + ": the pipeline output winding controls culling");
	}
}

void indexedCases(Context& context) {
	for (auto indexType: { Indium::TessellationControlPointIndexType::UInt16,
		Indium::TessellationControlPointIndexType::UInt32 }) {
		auto pipeline = makePipeline(context, "triPatch", Indium::TessellationPartitionMode::Integer,
			Indium::Winding::Clockwise, false, indexType);
		const ControlPoint points[] {
			{ { 0, 1, 0, 1 }, { .5f, 1 } }, { { 1, -1, 0, 1 }, { 1, 0 } }, { { -1, -1, 0, 1 }, { 0, 0 } },
		};
		const float tint[] { 1, 0, 0, 1 };
		auto factors = triangleFactors(1);
		auto pointBuffer = context.device->newBuffer(points, sizeof(points), Indium::ResourceOptions::StorageModeShared);
		auto tintBuffer = context.device->newBuffer(tint, sizeof(tint), Indium::ResourceOptions::StorageModeShared);
		auto factorBuffer = context.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
		const uint16_t indices16[] { 2, 1, 0 };
		const uint32_t indices32[] { 2, 1, 0 };
		auto indexBuffer = indexType == Indium::TessellationControlPointIndexType::UInt16
			? context.device->newBuffer(indices16, sizeof(indices16), Indium::ResourceOptions::StorageModeShared)
			: context.device->newBuffer(indices32, sizeof(indices32), Indium::ResourceOptions::StorageModeShared);
		const uint32_t arguments[] { 1, 1, 0, 0 };
		auto indirectBuffer = context.device->newBuffer(arguments, sizeof(arguments), Indium::ResourceOptions::StorageModeShared);
		for (bool indirect: { false, true }) {
			auto commandBuffer = context.queue->commandBuffer();
			auto encoder = commandBuffer->renderCommandEncoder(passFor(context));
			encoder->setRenderPipelineState(pipeline);
			encoder->setVertexBuffer(pointBuffer, 0, 0);
			encoder->setVertexBuffer(tintBuffer, 0, 1);
			encoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
			if (indirect) encoder->drawIndexedPatches(3, nullptr, 0, indexBuffer, 0, indirectBuffer, 0);
			else encoder->drawIndexedPatches(3, 0, 1, nullptr, 0, indexBuffer, 0, 1, 0);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
			report(read(context).red == targetSize * targetSize / 2,
				context.producer + ": indexed patch draw reads the selected control points");
		}
	}
}

void factorsFromKernel(Context& context) {
	auto pipeline = makePipeline(context, "triPatch", Indium::TessellationPartitionMode::Integer, Indium::Winding::Clockwise);
	auto compute = context.device->newComputePipelineState(context.library->newFunction("triFactors"));
	const ControlPoint points[] {
		{ { -1, -1, 0, 1 }, { 0, 0 } }, { { 1, -1, 0, 1 }, { 1, 0 } }, { { 0, 1, 0, 1 }, { .5f, 1 } },
	};
	const float tint[] { 1, 0, 0, 1 };
	const float level = 1;
	auto pointBuffer = context.device->newBuffer(points, sizeof(points), Indium::ResourceOptions::StorageModeShared);
	auto tintBuffer = context.device->newBuffer(tint, sizeof(tint), Indium::ResourceOptions::StorageModeShared);
	auto factorBuffer = context.device->newBuffer(8, Indium::ResourceOptions::StorageModeShared);
	std::memset(factorBuffer->contents(), 0, 8);
	auto levelBuffer = context.device->newBuffer(&level, sizeof(level), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = context.queue->commandBuffer();
	auto computeEncoder = commandBuffer->computeCommandEncoder();
	computeEncoder->setComputePipelineState(compute);
	computeEncoder->setBuffer(factorBuffer, 0, 0);
	computeEncoder->setBuffer(levelBuffer, 0, 1);
	computeEncoder->dispatchThreads({ 1, 1, 1 }, { 1, 1, 1 });
	computeEncoder->endEncoding();
	auto render = commandBuffer->renderCommandEncoder(passFor(context));
	render->setRenderPipelineState(pipeline);
	render->setVertexBuffer(pointBuffer, 0, 0);
	render->setVertexBuffer(tintBuffer, 0, 1);
	render->setTessellationFactorBuffer(factorBuffer, 0, 0);
	render->drawPatches(3, 0, 1, nullptr, 0, 1, 0);
	render->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	report(read(context).red == targetSize * targetSize / 2,
		context.producer + ": a kernel-written factor buffer is visible to the following render pass");
}

void factorStepCases(Context& context) {
	const ControlPoint onePatch[] {
		{ { -1, -1, 0, 1 }, { 0, 0 } }, { { 1, -1, 0, 1 }, { 1, 0 } }, { { 0, 1, 0, 1 }, { .5f, 1 } },
	};
	const ControlPoint twoPatches[] {
		{ { -3, -3, 0, 1 }, { 0, 0 } }, { { -2, -3, 0, 1 }, { 0, 0 } }, { { -3, -2, 0, 1 }, { 0, 0 } },
		{ { -1, -1, 0, 1 }, { 0, 0 } }, { { 1, -1, 0, 1 }, { 1, 0 } }, { { 0, 1, 0, 1 }, { .5f, 1 } },
	};
	const float oneTint[] { 1, 0, 0, 1 };
	const float twoTints[] { 0, 0, 0, 1, 1, 0, 0, 1 };
	auto make = [&](Indium::TessellationFactorStepFunction step) {
		Indium::RenderPipelineDescriptor descriptor {};
		descriptor.vertexFunction = context.library->newFunction("triPatch");
		descriptor.fragmentFunction = context.library->newFunction("shade");
		descriptor.vertexDescriptor = triangleVertexDescriptor();
		descriptor.colorAttachments.emplace_back();
		descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		descriptor.tessellationPartitionMode = Indium::TessellationPartitionMode::Integer;
		descriptor.tessellationFactorStepFunction = step;
		return context.device->newRenderPipelineState(descriptor);
	};
	auto draw = [&](Indium::TessellationFactorStepFunction step, const void* factors, size_t factorBytes,
		size_t offset, size_t stride, size_t patchStart, size_t instanceCount, size_t baseInstance) {
		auto pipeline = make(step);
		auto pointBuffer = context.device->newBuffer(patchStart ? twoPatches : onePatch,
			patchStart ? sizeof(twoPatches) : sizeof(onePatch), Indium::ResourceOptions::StorageModeShared);
		auto tintBuffer = context.device->newBuffer(patchStart ? twoTints : oneTint,
			patchStart ? sizeof(twoTints) : sizeof(oneTint), Indium::ResourceOptions::StorageModeShared);
		auto factorBuffer = context.device->newBuffer(factors, factorBytes, Indium::ResourceOptions::StorageModeShared);
		auto commandBuffer = context.queue->commandBuffer();
		auto encoder = commandBuffer->renderCommandEncoder(passFor(context));
		encoder->setRenderPipelineState(pipeline);
		encoder->setVertexBuffer(pointBuffer, 0, 0);
		encoder->setVertexBuffer(tintBuffer, 0, 1);
		encoder->setTessellationFactorBuffer(factorBuffer, offset, stride);
		encoder->drawPatches(3, patchStart, 1, nullptr, 0, instanceCount, baseInstance);
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();
		return read(context);
	};
	auto one = triangleFactors(1);
	std::array<uint16_t, 6> withOffset { 0, 0, one[0], one[1], one[2], one[3] };
	report(draw(Indium::TessellationFactorStepFunction::Constant, withOffset.data(), sizeof(withOffset),
		4, 0, 0, 1, 0).colored != 0, context.producer + ": a constant factor record honors the buffer offset");
	std::array<uint16_t, 8> perInstance {};
	std::copy(one.begin(), one.end(), perInstance.begin() + 4);
	report(draw(Indium::TessellationFactorStepFunction::PerInstance, perInstance.data(), sizeof(perInstance),
		0, 8, 0, 2, 7).colored != 0, context.producer + ": per-instance factors use instance stride and base instance");
	std::array<uint16_t, 16> combined {};
	std::copy(one.begin(), one.end(), combined.begin() + 12);
	report(draw(Indium::TessellationFactorStepFunction::PerPatchAndPerInstance, combined.data(), sizeof(combined),
		0, 16, 1, 2, 5).colored != 0, context.producer + ": per-patch-and-instance factors use both strides");

	auto instanceColor = draw(Indium::TessellationFactorStepFunction::Constant, one.data(), sizeof(one),
		0, 0, 0, 1, 1);
	report(instanceColor.pixels[targetSize / 2 * targetSize + targetSize / 2] == 0xff00ffffu,
		context.producer + ": instance_id includes the base instance");
}

void quadCase(Context& context) {
	auto pipeline = makePipeline(context, "quadPatch", Indium::TessellationPartitionMode::Integer, Indium::Winding::Clockwise);
	const ControlPoint points[] {
		{ { -1, -1, 0, 1 }, { 0, 0 } }, { { 1, -1, 0, 1 }, { 1, 0 } },
		{ { -1, 1, 0, 1 }, { 0, 1 } }, { { 1, 1, 0, 1 }, { 1, 1 } },
	};
	const float tint[] { 0, 0, 0, 1 };
	auto factors = quadFactors(0x3c00);
	auto pointBuffer = context.device->newBuffer(points, sizeof(points), Indium::ResourceOptions::StorageModeShared);
	auto tintBuffer = context.device->newBuffer(tint, sizeof(tint), Indium::ResourceOptions::StorageModeShared);
	auto factorBuffer = context.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = context.queue->commandBuffer();
	auto encoder = commandBuffer->renderCommandEncoder(passFor(context));
	encoder->setRenderPipelineState(pipeline);
	encoder->setVertexBuffer(pointBuffer, 0, 0);
	encoder->setVertexBuffer(tintBuffer, 0, 1);
	encoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
	encoder->drawPatches(4, 0, 1, nullptr, 0, 1, 0);
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	report(read(context).colored == targetSize * targetSize,
		context.producer + ": quad patch covers the known full target");
}

void openQuadCase(Context& context) {
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = context.library->newFunction("quadFree");
	descriptor.fragmentFunction = context.library->newFunction("shade");
	descriptor.colorAttachments.emplace_back();
	descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
	descriptor.tessellationPartitionMode = Indium::TessellationPartitionMode::Integer;
	auto pipeline = context.device->newRenderPipelineState(descriptor);
	const float offsets[] { 0, 0, 0, 0 };
	auto factors = quadFactors(0x3c00);
	auto offsetBuffer = context.device->newBuffer(offsets, sizeof(offsets), Indium::ResourceOptions::StorageModeShared);
	auto factorBuffer = context.device->newBuffer(factors.data(), sizeof(factors), Indium::ResourceOptions::StorageModeShared);
	auto commandBuffer = context.queue->commandBuffer();
	auto encoder = commandBuffer->renderCommandEncoder(passFor(context));
	encoder->setRenderPipelineState(pipeline);
	encoder->setVertexBuffer(offsetBuffer, 0, 0);
	encoder->setTessellationFactorBuffer(factorBuffer, 0, 0);
	encoder->drawPatches(4, 0, 1, nullptr, 0, 1, 0);
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	report(read(context).colored == targetSize * targetSize,
		context.producer + ": a patch function without a fixed control-point count draws");
}

}

int main() {
	Indium::init(nullptr, 0, false);
	{
		auto devices = Indium::copyAllDevices();
		if (devices.empty()) {
			std::puts("SKIP no device");
			Indium::finit();
			return 0;
		}
		auto device = Indium::createSystemDefaultDevice();
		bool polling = true;
		std::thread thread([&] { while (polling) device->pollEvents(UINT64_MAX); });
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm,
			targetSize, targetSize, false);
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		for (bool mslc: { false, true }) {
			Context context;
			context.device = device;
			context.queue = device->newCommandQueue();
			context.target = device->newTexture(descriptor);
			context.producer = mslc ? "mslc" : "metallib";
			std::string error;
			if (mslc) {
				auto reflection = mslcReflection();
				context.library = device->newLibrary(tess_mslc, tess_mslc_len, reflection, &error);
			} else {
				context.library = device->newLibrary(tess, tess_len, &error);
			}
			report(context.library != nullptr, context.producer + ": library loads: " + error);
			if (!context.library) continue;
			basicCases(context);
			indexedCases(context);
			factorsFromKernel(context);
			factorStepCases(context);
			quadCase(context);
			openQuadCase(context);
		}
		polling = false;
		device->wakeupEventLoop();
		thread.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
