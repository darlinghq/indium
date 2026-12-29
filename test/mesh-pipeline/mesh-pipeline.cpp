// Copyright (C) 2026 Lubos Dolezel

#include "mesh-metallib.h"
#include "ordinary-frag-spv.h"
#include "ordinary-vert-spv.h"
#include "payload-frag-spv.h"
#include "payload-mesh-spv.h"
#include "payload-task-spv.h"
#include "shader-validation.hpp"
#ifdef INDIUM_TEST_MSLC_SOURCE
#include "large-meshOnly-spv.h"
#include "more-lateCount-spv.h"
#include "more-layerViewport-spv.h"
#include "more-meshConstants-spv.h"
#include "more-meshPayload-spv.h"
#include "more-meshThreadSizes-spv.h"
#include "more-noGrid-spv.h"
#include "more-objectConstants-spv.h"
#include "more-objectMemory-spv.h"
#include "more-objectResources-spv.h"
#include "more-shadeColor-spv.h"
#include "more-shadeDual-spv.h"
#include "more-shadeImageblock-spv.h"
#include "more-shadeLayer-spv.h"
#include "more-simpleTriangle-spv.h"
#include "more-meshResources-spv.h"
#include "source-meshFromPayload-spv.h"
#include "source-meshLines-spv.h"
#include "source-meshOnly-spv.h"
#include "source-meshPoints-spv.h"
#include "source-obj-spv.h"
#include "source-shade-spv.h"
#endif

#include <indium/indium.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool condition, const char* name) {
	std::printf("%s %s\n", condition ? "PASS" : "FAIL", name);
	failures += !condition;
}

struct Float4 {
	float x, y, z, w;
};

struct Scene {
	std::shared_ptr<Indium::Device> device;
	std::shared_ptr<Indium::CommandQueue> queue;
	std::shared_ptr<Indium::Library> library;
	std::shared_ptr<Indium::Buffer> offsets;

	explicit Scene(std::shared_ptr<Indium::Device> value): device(std::move(value)), queue(device->newCommandQueue()) {
		std::string error;
		library = device->newLibrary(mesh_metallib, mesh_metallib_len, &error);
		if (!library) throw std::runtime_error(error);
		const Float4 values[4] {
			{ -0.9f, -0.9f, 0.0f, 0.0f }, { -0.2f, -0.9f, 0.0f, 0.0f },
			{ -0.9f, -0.2f, 0.0f, 0.0f }, { -0.2f, -0.2f, 0.0f, 0.0f },
		};
		offsets = device->newBuffer(values, sizeof(values), Indium::ResourceOptions::StorageModeShared);
	}

	std::shared_ptr<Indium::RenderPipelineState> pipeline(const char* mesh, bool object, bool fragment = true, bool depth = false) {
		Indium::MeshRenderPipelineDescriptor descriptor {};
		if (object) descriptor.objectFunction = library->newFunction("obj");
		descriptor.meshFunction = library->newFunction(mesh);
		if (fragment) {
			descriptor.fragmentFunction = library->newFunction("shade");
			descriptor.colorAttachments.resize(1);
			descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		}
		if (depth) descriptor.depthAttachmentPixelFormat = Indium::PixelFormat::Depth32Float;
		return device->newRenderPipelineState(descriptor);
	}

	std::vector<float> drawDepth(const std::shared_ptr<Indium::RenderPipelineState>& pipeline, Indium::Size threads = { 1, 1, 1 }) {
		constexpr size_t side = 96;
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, side, side, false);
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto depth = device->newTexture(descriptor);
		Indium::RenderPassDescriptor pass {};
		pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
		pass.depthAttachment->texture = depth;
		pass.depthAttachment->loadAction = Indium::LoadAction::Clear;
		pass.depthAttachment->storeAction = Indium::StoreAction::Store;
		pass.depthAttachment->clearDepth = 1.0;
		Indium::DepthStencilDescriptor depthStateDescriptor {};
		depthStateDescriptor.depthCompareFunction = Indium::CompareFunction::Always;
		depthStateDescriptor.depthWriteEnabled = true;
		auto commands = queue->commandBuffer();
		auto encoder = commands->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(pipeline);
		encoder->setDepthStencilState(device->newDepthStencilState(depthStateDescriptor));
		encoder->setViewport({ 0, 0, side, side, 0, 1 });
		encoder->setScissorRect({ side, side, 0, 0 });
		encoder->setMeshBuffer(offsets, 0, 0);
		encoder->drawMeshThreadgroups({ 4, 1, 1 }, { 1, 1, 1 }, threads);
		encoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		std::vector<float> values(side * side);
		depth->getBytes(Indium::Region::make2D(0, 0, side, side), 0, values.data(), side * sizeof(float));
		return values;
	}

	template<typename Draw>
	std::vector<uint32_t> draw(const std::shared_ptr<Indium::RenderPipelineState>& pipeline, bool object, Draw&& drawCall,
		bool mesh = true) {
		constexpr size_t side = 96;
		auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
		textureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto target = device->newTexture(textureDescriptor);
		Indium::RenderPassDescriptor pass {};
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = target;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
		auto commands = queue->commandBuffer();
		auto encoder = commands->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(pipeline);
		encoder->setViewport({ 0, 0, side, side, 0, 1 });
		encoder->setScissorRect({ side, side, 0, 0 });
		if (object) {
			encoder->setObjectBuffer(offsets, 0, 0);
		}
		if (mesh) encoder->setMeshBuffer(offsets, 0, 0);
		drawCall(*encoder);
		encoder->endEncoding();
		commands->commit();
		commands->waitUntilCompleted();
		std::vector<uint32_t> pixels(side * side);
		target->getBytes(Indium::Region::make2D(0, 0, side, side), 0, pixels.data(), side * sizeof(uint32_t));
		return pixels;
	}
};

size_t covered(const std::vector<uint32_t>& pixels) {
	size_t result = 0;
	for (uint32_t pixel: pixels) result += pixel != 0;
	return result;
}

size_t coveredRect(const std::vector<uint32_t>& pixels, size_t x, size_t y) {
	size_t result = 0;
	for (size_t row = y; row < y + 24; ++row) {
		for (size_t column = x; column < x + 24; ++column) result += pixels[row * 96 + column] != 0;
	}
	return result;
}

std::shared_ptr<Indium::Library> glslLibrary(const std::shared_ptr<Indium::Device>& device,
	const unsigned char* bytes, size_t length, const char* name, Indium::FunctionReflection function) {
	Indium::LibraryReflection reflection;
	reflection.functions.emplace(name, std::move(function));
	reflection.entryPointModules[name] = std::vector<uint8_t>(bytes, bytes + length);
	std::string error;
	auto result = device->newLibrary(bytes, length, reflection, &error);
	if (!result) throw std::runtime_error(error);
	return result;
}

#ifdef INDIUM_TEST_MSLC_SOURCE
std::shared_ptr<Indium::Library> sourceLibrary(const std::shared_ptr<Indium::Device>& device, bool largeMesh = false) {
	Indium::LibraryReflection reflection;
	const auto interface = [] {
		return std::vector<Indium::StageInterfaceField> {
			{ "uv", "float2", 0, false }, { "color", "float4", 1, true },
		};
	};
	Indium::FunctionReflection object;
	object.functionType = Indium::FunctionType::Object;
	object.maxTotalThreadgroupsPerMeshGrid = 4;
	object.payloadMemoryLength = 80;
	object.payloadMemoryAlignment = 16;
	Indium::BindingDescriptor offsetBinding;
	offsetBinding.type = Indium::BindingType::Buffer;
	offsetBinding.index = 0;
	offsetBinding.internalIndex = 0;
	object.bindings.push_back(offsetBinding);
	reflection.functions.emplace("obj", object);
	Indium::FunctionReflection payloadMesh;
	payloadMesh.functionType = Indium::FunctionType::Mesh;
	payloadMesh.payloadMemoryLength = 80;
	payloadMesh.payloadMemoryAlignment = 16;
	payloadMesh.meshSharedMemoryLength = 32;
	payloadMesh.stageInterface = interface();
	reflection.functions.emplace("meshFromPayload", payloadMesh);
	Indium::FunctionReflection mesh = payloadMesh;
	mesh.payloadMemoryLength = 0;
	mesh.payloadMemoryAlignment = 0;
	if (largeMesh) mesh.meshSharedMemoryLength = 64 * 4 * sizeof(uint32_t);
	mesh.bindings.push_back(offsetBinding);
	reflection.functions.emplace("meshOnly", mesh);
	Indium::FunctionReflection lines;
	lines.functionType = Indium::FunctionType::Mesh;
	lines.meshSharedMemoryLength = 48;
	lines.stageInterface = { { "uv", "float2", 0, false } };
	reflection.functions.emplace("meshLines", lines);
	Indium::FunctionReflection points = lines;
	points.meshSharedMemoryLength = 32;
	reflection.functions.emplace("meshPoints", points);
	Indium::FunctionReflection fragment;
	fragment.functionType = Indium::FunctionType::Fragment;
	fragment.stageInterface = {
		{ "uv", "float2", 0, false }, { "color", "float4", 1, false },
	};
	reflection.functions.emplace("shade", fragment);
	const auto module = [&](const char* name, const unsigned char* bytes, size_t length) {
		reflection.entryPointModules[name] = std::vector<uint8_t>(bytes, bytes + length);
	};
	module("obj", source_obj_spv, source_obj_spv_len);
	module("meshFromPayload", source_meshFromPayload_spv, source_meshFromPayload_spv_len);
	if (largeMesh) module("meshOnly", large_meshOnly_spv, large_meshOnly_spv_len);
	else module("meshOnly", source_meshOnly_spv, source_meshOnly_spv_len);
	module("meshLines", source_meshLines_spv, source_meshLines_spv_len);
	module("meshPoints", source_meshPoints_spv, source_meshPoints_spv_len);
	module("shade", source_shade_spv, source_shade_spv_len);
	std::string error;
	auto result = device->newLibrary(source_shade_spv, source_shade_spv_len, reflection, &error);
	if (!result) throw std::runtime_error(error);
	return result;
}

std::shared_ptr<Indium::Library> moreLibrary(const std::shared_ptr<Indium::Device>& device) {
	Indium::LibraryReflection reflection;
	const auto mesh = [&](const char* name, size_t shared = 32) -> Indium::FunctionReflection& {
		Indium::FunctionReflection function;
		function.functionType = Indium::FunctionType::Mesh;
		function.meshSharedMemoryLength = shared;
		function.stageInterface = { { "color", "float4", 0, true } };
		return reflection.functions.emplace(name, std::move(function)).first->second;
	};
	mesh("simpleTriangle");
	mesh("lateCount");
	mesh("layerViewport", 16);
	mesh("meshThreadSizes");
	Indium::FunctionReflection noGrid;
	noGrid.functionType = Indium::FunctionType::Object;
	noGrid.maxTotalThreadgroupsPerMeshGrid = 1;
	reflection.functions.emplace("noGrid", noGrid);
	Indium::FunctionReflection memory = noGrid;
	memory.payloadMemoryLength = 4;
	memory.payloadMemoryAlignment = 4;
	memory.threadgroupArguments.push_back({ 0, 3, 4 });
	reflection.functions.emplace("objectMemory", memory);
	auto& payload = mesh("meshPayload");
	payload.payloadMemoryLength = 4;
	payload.payloadMemoryAlignment = 4;
	Indium::FunctionReflection objectConstants = noGrid;
	objectConstants.payloadMemoryLength = 4;
	objectConstants.payloadMemoryAlignment = 4;
	objectConstants.functionConstants.push_back({ "objectShift", Indium::FunctionConstantType::Float, 3, 65539, 131075, {} });
	reflection.functions.emplace("objectConstants", objectConstants);
	auto& meshConstants = mesh("meshConstants");
	meshConstants.payloadMemoryLength = 4;
	meshConstants.payloadMemoryAlignment = 4;
	meshConstants.functionConstants.push_back({ "meshGreen", Indium::FunctionConstantType::Float, 4, 65540, 131076, {} });
	Indium::BindingDescriptor resourceBuffer;
	resourceBuffer.type = Indium::BindingType::Buffer;
	resourceBuffer.index = 0;
	resourceBuffer.internalIndex = 0;
	Indium::BindingDescriptor resourceTexture;
	resourceTexture.type = Indium::BindingType::Texture;
	resourceTexture.index = 0;
	resourceTexture.internalIndex = 1;
	Indium::BindingDescriptor resourceSampler;
	resourceSampler.type = Indium::BindingType::Sampler;
	resourceSampler.index = 0;
	resourceSampler.internalIndex = 2;
	Indium::FunctionReflection objectResources = noGrid;
	objectResources.payloadMemoryLength = 16;
	objectResources.payloadMemoryAlignment = 16;
	objectResources.bindings = { resourceBuffer, resourceTexture, resourceSampler };
	objectResources.textureFlags = Indium::FunctionReflection::TextureFlags { 64, 32, 64, 80 };
	reflection.functions.emplace("objectResources", objectResources);
	auto& meshResources = mesh("meshResources");
	meshResources.payloadMemoryLength = 16;
	meshResources.payloadMemoryAlignment = 16;
	meshResources.bindings = { resourceBuffer, resourceTexture, resourceSampler };
	meshResources.textureFlags = Indium::FunctionReflection::TextureFlags { 96, 32, 96, 112 };
	for (const char* name: { "shadeColor", "shadeLayer", "shadeDual" }) {
		Indium::FunctionReflection fragment;
		fragment.functionType = Indium::FunctionType::Fragment;
		fragment.stageInterface = { { "color", "float4", 0, false } };
		reflection.functions.emplace(name, std::move(fragment));
	}
	Indium::FunctionReflection imageblockFragment;
	imageblockFragment.functionType = Indium::FunctionType::Fragment;
	imageblockFragment.fragmentImageblock = true;
	reflection.functions.emplace("shadeImageblock", std::move(imageblockFragment));
	const auto module = [&](const char* name, const unsigned char* bytes, size_t length) {
		reflection.entryPointModules[name] = std::vector<uint8_t>(bytes, bytes + length);
	};
	module("simpleTriangle", more_simpleTriangle_spv, more_simpleTriangle_spv_len);
	module("lateCount", more_lateCount_spv, more_lateCount_spv_len);
	module("layerViewport", more_layerViewport_spv, more_layerViewport_spv_len);
	module("noGrid", more_noGrid_spv, more_noGrid_spv_len);
	module("objectMemory", more_objectMemory_spv, more_objectMemory_spv_len);
	module("meshPayload", more_meshPayload_spv, more_meshPayload_spv_len);
	module("objectConstants", more_objectConstants_spv, more_objectConstants_spv_len);
	module("meshConstants", more_meshConstants_spv, more_meshConstants_spv_len);
	module("meshThreadSizes", more_meshThreadSizes_spv, more_meshThreadSizes_spv_len);
	module("objectResources", more_objectResources_spv, more_objectResources_spv_len);
	module("meshResources", more_meshResources_spv, more_meshResources_spv_len);
	module("shadeColor", more_shadeColor_spv, more_shadeColor_spv_len);
	module("shadeLayer", more_shadeLayer_spv, more_shadeLayer_spv_len);
	module("shadeDual", more_shadeDual_spv, more_shadeDual_spv_len);
	module("shadeImageblock", more_shadeImageblock_spv, more_shadeImageblock_spv_len);
	std::string error;
	auto result = device->newLibrary(more_shadeColor_spv, more_shadeColor_spv_len, reflection, &error);
	if (!result) throw std::runtime_error(error);
	return result;
}
#endif

}

int main(int argc, char** argv) {
	char defaultValidator[] = "spirv-val";
	char* validator = argc > 1 ? argv[1] : defaultValidator;
	Indium::init(nullptr, 0, false);
	auto device = Indium::createSystemDefaultDevice();
	if (!device) {
		std::printf("SKIP no device\n");
		return 0;
	}
	startShaderModuleValidation();
	std::atomic<bool> polling { true };
	std::thread poll([&] { while (polling) device->pollEvents(UINT64_MAX); });
	try {
		Scene scene(device);
		Indium::FunctionReflection taskReflection;
		taskReflection.functionType = Indium::FunctionType::Object;
		taskReflection.maxTotalThreadsPerThreadgroup = 1;
		taskReflection.maxTotalThreadgroupsPerMeshGrid = 4;
		taskReflection.payloadMemoryLength = 80;
		taskReflection.payloadMemoryAlignment = 16;
		auto taskLibrary = glslLibrary(device, payload_task_spv, payload_task_spv_len, "main", taskReflection);
		Indium::FunctionReflection meshReflection;
		meshReflection.functionType = Indium::FunctionType::Mesh;
		meshReflection.maxTotalThreadsPerThreadgroup = 1;
		meshReflection.payloadMemoryLength = 80;
		meshReflection.payloadMemoryAlignment = 16;
		meshReflection.stageInterface = {
			{ "uv", "float2", 0, false }, { "color", "float4", 1, true },
		};
		auto glslMeshLibrary = glslLibrary(device, payload_mesh_spv, payload_mesh_spv_len, "main", meshReflection);
		Indium::FunctionReflection fragmentReflection;
		fragmentReflection.functionType = Indium::FunctionType::Fragment;
		fragmentReflection.stageInterface = {
			{ "uv", "float2", 0, false }, { "color", "float4", 1, false },
		};
		auto fragmentLibrary = glslLibrary(device, payload_frag_spv, payload_frag_spv_len, "main", fragmentReflection);
		Indium::MeshRenderPipelineDescriptor glslDescriptor;
		glslDescriptor.objectFunction = taskLibrary->newFunction("main");
		glslDescriptor.meshFunction = glslMeshLibrary->newFunction("main");
		glslDescriptor.fragmentFunction = fragmentLibrary->newFunction("main");
		glslDescriptor.colorAttachments.resize(1);
		glslDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		auto glslPipeline = device->newRenderPipelineState(glslDescriptor);
		auto glslPayload = scene.draw(glslPipeline, true, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(covered(glslPayload) == 1176
			&& glslPayload[84 * 96 + 11] == 0xff00ff07 && glslPayload[84 * 96 + 45] == 0xff00ff47
			&& glslPayload[51 * 96 + 11] == 0xff00ff87 && glslPayload[51 * 96 + 45] == 0xff00ffc7,
			"hand-written GLSL task payload and filled mesh triangles match the exact image");
		Indium::FunctionReflection ordinaryVertexReflection;
		ordinaryVertexReflection.functionType = Indium::FunctionType::Vertex;
		ordinaryVertexReflection.stageInterface = {
			{ "uv", "Dv2_f", 3, false }, { "color", "Dv4_f", 4, false },
		};
		auto ordinaryVertexLibrary = glslLibrary(device, ordinary_vert_spv, ordinary_vert_spv_len,
			"main", ordinaryVertexReflection);
		Indium::FunctionReflection ordinaryFragmentReflection;
		ordinaryFragmentReflection.functionType = Indium::FunctionType::Fragment;
		auto ordinaryFragmentLibrary = glslLibrary(device, ordinary_frag_spv, ordinary_frag_spv_len,
			"main", ordinaryFragmentReflection);
		Indium::RenderPipelineDescriptor ordinaryDescriptor;
		ordinaryDescriptor.vertexFunction = ordinaryVertexLibrary->newFunction("main");
		ordinaryDescriptor.fragmentFunction = ordinaryFragmentLibrary->newFunction("main");
		ordinaryDescriptor.inputPrimitiveTopology = Indium::PrimitiveTopologyClass::Triangle;
		ordinaryDescriptor.colorAttachments.resize(1);
		ordinaryDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		auto ordinaryPipeline = device->newRenderPipelineState(ordinaryDescriptor);
		auto airFragmentDescriptor = ordinaryDescriptor;
		airFragmentDescriptor.fragmentFunction = scene.library->newFunction("shade");
		auto airFragmentPipeline = device->newRenderPipelineState(airFragmentDescriptor);
		auto ordinaryImage = scene.draw(airFragmentPipeline, false, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
		}, false);
		report(std::all_of(ordinaryImage.begin(), ordinaryImage.end(), [](uint32_t pixel) {
			return pixel == 0xff00ff00;
		}), "an ordinary draw links the fragment from the mixed AIR library");
		auto pointDepthOnly = scene.pipeline("meshPoints", false, false, true);
		auto pointDepth = scene.drawDepth(pointDepthOnly, { 4, 1, 1 });
		report(std::count_if(pointDepth.begin(), pointDepth.end(), [](float value) { return value < 1.0f; }) > 0,
			"mesh points rasterize without a fragment stage");
		auto lineDepthOnly = scene.pipeline("meshLines", false, false, true);
		auto lineDepth = scene.drawDepth(lineDepthOnly, { 8, 1, 1 });
		report(std::count_if(lineDepth.begin(), lineDepth.end(), [](float value) { return value < 1.0f; }) > 0,
			"mesh lines rasterize without a fragment stage");
		auto triangleDepthOnly = scene.pipeline("meshOnly", false, false, true);
		auto triangleDepth = scene.drawDepth(triangleDepthOnly);
		report(std::count_if(triangleDepth.begin(), triangleDepth.end(), [](float value) { return value < 1.0f; }) > 0,
			"filled mesh triangles rasterize without a fragment stage");
		auto meshOnly = scene.pipeline("meshOnly", false);
		auto direct = scene.draw(meshOnly, false, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreadgroups({ 4, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(covered(direct) == 2304
			&& coveredRect(direct, 5, 67) == 576 && coveredRect(direct, 38, 67) == 576
			&& coveredRect(direct, 5, 34) == 576 && coveredRect(direct, 38, 34) == 576
			&& direct[84 * 96 + 11] == 0xffff0707 && direct[84 * 96 + 45] == 0xffff0708
			&& direct[51 * 96 + 11] == 0xffff0607 && direct[51 * 96 + 45] == 0xffff0608,
			"filled triangles cover four exact blue quads and interpolate uv");

		auto objectMesh = scene.pipeline("meshFromPayload", true);
		auto object = scene.draw(objectMesh, true, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(covered(object) == 1176
			&& object[84 * 96 + 11] == 0xff00ff07 && object[84 * 96 + 45] == 0xff00ff47
			&& object[51 * 96 + 11] == 0xff00ff87 && object[51 * 96 + 45] == 0xff00ffc7,
			"object payload places four coloured quads and culls each second triangle");
		auto objectWithoutPayload = scene.pipeline("meshOnly", true);
		auto emitted = scene.draw(objectWithoutPayload, true, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(covered(emitted) > 0, "an object stage emits mesh work without consuming its payload");

#ifdef INDIUM_TEST_MSLC_SOURCE
		auto source = sourceLibrary(device);
		const auto sourcePipeline = [&](const char* meshName, bool objectStage, bool fragmentStage, bool depth) {
			Indium::MeshRenderPipelineDescriptor descriptor;
			if (objectStage) descriptor.objectFunction = source->newFunction("obj");
			descriptor.meshFunction = source->newFunction(meshName);
			if (fragmentStage) {
				descriptor.fragmentFunction = source->newFunction("shade");
				descriptor.colorAttachments.resize(1);
				descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
			}
			if (depth) descriptor.depthAttachmentPixelFormat = Indium::PixelFormat::Depth32Float;
			return device->newRenderPipelineState(descriptor);
		};
		auto sourcePointDepth = scene.drawDepth(sourcePipeline("meshPoints", false, false, true), { 4, 1, 1 });
		auto sourceLineDepth = scene.drawDepth(sourcePipeline("meshLines", false, false, true), { 8, 1, 1 });
		auto sourceTriangleDepth = scene.drawDepth(sourcePipeline("meshOnly", false, false, true));
		auto sourceDirect = scene.draw(sourcePipeline("meshOnly", false, true, false), false,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 4, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		auto sourceObject = scene.draw(sourcePipeline("meshFromPayload", true, true, false), true,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		auto sourceEmitted = scene.draw(sourcePipeline("meshOnly", true, true, false), true,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		report(sourcePointDepth == pointDepth && sourceLineDepth == lineDepth
			&& sourceTriangleDepth == triangleDepth && sourceDirect == direct
			&& sourceObject == object && sourceEmitted == emitted,
			"mslc source pipelines match every fixture metallib pipeline byte for byte");
		source = sourceLibrary(device, true);
		auto largeSource = scene.draw(sourcePipeline("meshOnly", false, true, false), false,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 4, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		report(largeSource == direct, "a 64-primitive mesh preserves the index and cull image");

		auto more = moreLibrary(device);
		auto sourceVertexReflection = ordinaryVertexReflection;
		sourceVertexReflection.stageInterface = { { "color", "float4", 4, false } };
		auto sourceVertex = glslLibrary(device, ordinary_vert_spv, ordinary_vert_spv_len,
			"main", sourceVertexReflection);
		auto sourceFragmentDescriptor = ordinaryDescriptor;
		sourceFragmentDescriptor.vertexFunction = sourceVertex->newFunction("main");
		sourceFragmentDescriptor.fragmentFunction = more->newFunction("shadeColor");
		auto ordinarySourceImage = scene.draw(device->newRenderPipelineState(sourceFragmentDescriptor), false,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
			}, false);
		report(std::all_of(ordinarySourceImage.begin(), ordinarySourceImage.end(), [](uint32_t pixel) {
			return pixel == 0xff00ff00;
		}), "an ordinary draw links the per-primitive source fragment as a regular varying");
		const auto morePipeline = [&](std::shared_ptr<Indium::Function> meshFunction,
			std::shared_ptr<Indium::Function> objectFunction = nullptr,
			const char* fragmentName = "shadeColor") {
			Indium::MeshRenderPipelineDescriptor descriptor;
			descriptor.objectFunction = std::move(objectFunction);
			descriptor.meshFunction = std::move(meshFunction);
			descriptor.fragmentFunction = more->newFunction(fragmentName);
			descriptor.colorAttachments.resize(1);
			descriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
			return device->newRenderPipelineState(descriptor);
		};
		auto noGridImage = scene.draw(morePipeline(more->newFunction("simpleTriangle"), more->newFunction("noGrid")), true,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		report(covered(noGridImage) == 0, "an object function that sets no mesh grid draws nothing");
		auto lateImage = scene.draw(morePipeline(more->newFunction("lateCount")), false,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		report(covered(lateImage) > 2500 && lateImage[48 * 96 + 48] == 0xff00ff00,
			"a smaller primitive count set last suppresses the second primitive");
		auto memoryImage = scene.draw(morePipeline(more->newFunction("meshPayload"), more->newFunction("objectMemory")), true,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.setObjectThreadgroupMemoryLength(sizeof(float), 0);
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		report(memoryImage[48 * 96 + 60] == 0xff00ffff,
			"object threadgroup memory reaches the mesh payload and changes the image");
		const auto floatBits = [](float value) {
			uint32_t result;
			std::memcpy(&result, &value, sizeof(result));
			return result;
		};
		Indium::FunctionConstantValues objectValues;
		objectValues.setValue(3, Indium::FunctionConstantType::Float, floatBits(-0.25f));
		Indium::FunctionConstantValues meshValues;
		meshValues.setValue(4, Indium::FunctionConstantType::Float, floatBits(0.5f));
		auto constantsImage = scene.draw(morePipeline(more->newFunction("meshConstants", meshValues),
			more->newFunction("objectConstants", objectValues)), true,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			});
		report(constantsImage[48 * 96 + 36] == 0xffff8000,
			"function constants in object and mesh stages both change the image");
		const Float4 objectValue { 0.1f, 0, 0, 0 };
		const Float4 meshValue { 0, 0, 0.3f, 0 };
		auto objectBuffer = device->newBuffer(&objectValue, sizeof(objectValue), Indium::ResourceOptions::StorageModeShared);
		auto meshBuffer = device->newBuffer(&meshValue, sizeof(meshValue), Indium::ResourceOptions::StorageModeShared);
		auto resourceTextureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, 1, 1, false);
		resourceTextureDescriptor.resourceOptions = Indium::ResourceOptions::StorageModeShared;
		resourceTextureDescriptor.usage = Indium::TextureUsage::ShaderRead;
		auto objectTexture = device->newTexture(resourceTextureDescriptor);
		auto meshTexture = device->newTexture(resourceTextureDescriptor);
		const Float4 objectTexel { 0, 0.2f, 0, 0 };
		const Float4 meshTexel { 0.4f, 0, 0, 0 };
		objectTexture->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, &objectTexel, sizeof(objectTexel));
		meshTexture->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, &meshTexel, sizeof(meshTexel));
		auto sampler = device->newSamplerState(Indium::SamplerDescriptor {});
		auto resourcesImage = scene.draw(morePipeline(more->newFunction("meshResources"),
			more->newFunction("objectResources")), true, [&](Indium::RenderCommandEncoder& encoder) {
			encoder.setObjectBuffer(objectBuffer, 0, 0);
			encoder.setObjectTexture(objectTexture, 0);
			encoder.setObjectSamplerState(sampler, 0);
			encoder.setMeshBuffer(meshBuffer, 0, 0);
			encoder.setMeshTexture(meshTexture, 0);
			encoder.setMeshSamplerState(sampler, 0);
			encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(resourcesImage[48 * 96 + 48] == 0xff4c3380,
			"object and mesh buffers, textures and samplers all contribute to one image");
		auto nullObjectImage = scene.draw(morePipeline(more->newFunction("meshResources"),
			more->newFunction("objectResources")), true, [&](Indium::RenderCommandEncoder& encoder) {
			encoder.setObjectBuffer(objectBuffer, 0, 0);
			encoder.setObjectSamplerState(sampler, 0);
			encoder.setMeshBuffer(meshBuffer, 0, 0);
			encoder.setMeshTexture(meshTexture, 0);
			encoder.setMeshSamplerState(sampler, 0);
			encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(nullObjectImage[48 * 96 + 48] == 0xff4c9980,
			"object and mesh texture flags distinguish a nil object texture from a bound mesh texture at the same index");
		Indium::MeshRenderPipelineDescriptor orderedImageblock;
		orderedImageblock.meshFunction = more->newFunction("simpleTriangle");
		orderedImageblock.fragmentFunction = more->newFunction("shadeImageblock");
		bool refusedImageblock = false;
		try {
			device->newRenderPipelineState(orderedImageblock);
		} catch (const std::invalid_argument& error) {
			refusedImageblock = std::string(error.what()).find("ordered fragment imageblock access") != std::string::npos;
		}
		report(refusedImageblock, "mesh pipelines name the missing ordered fragment imageblock support");
		auto sizesImage = scene.draw(morePipeline(more->newFunction("meshThreadSizes")), false,
			[](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
				encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 2, 1, 1 });
			});
		report(sizesImage[48 * 96 + 24] == 0xff0000ff && sizesImage[48 * 96 + 72] == 0xff00ff00,
			"two mesh draws in one encoder use their different threadgroup sizes");

		Indium::MeshRenderPipelineDescriptor layerPipelineDescriptor;
		layerPipelineDescriptor.meshFunction = more->newFunction("layerViewport");
		layerPipelineDescriptor.fragmentFunction = more->newFunction("shadeLayer");
		layerPipelineDescriptor.colorAttachments.resize(1);
		layerPipelineDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		auto layerPipeline = device->newRenderPipelineState(layerPipelineDescriptor);
		auto layerTextureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 96, 96, false);
		layerTextureDescriptor.textureType = Indium::TextureType::e2DArray;
		layerTextureDescriptor.arrayLength = 2;
		layerTextureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto layerTarget = device->newTexture(layerTextureDescriptor);
		Indium::RenderPassDescriptor layerPass;
		layerPass.colorAttachments.resize(1);
		layerPass.colorAttachments[0].texture = layerTarget;
		layerPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		layerPass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		layerPass.renderTargetArrayLength = 2;
		{
			auto commands = scene.queue->commandBuffer();
			auto encoder = commands->renderCommandEncoder(layerPass);
			encoder->setRenderPipelineState(layerPipeline);
			const Indium::Viewport viewports[2] {
				{ 0, 0, 48, 96, 0, 1 }, { 48, 0, 48, 96, 0, 1 },
			};
			const Indium::ScissorRect scissors[2] {
				{ 96, 48, 0, 0 }, { 96, 48, 48, 0 },
			};
			encoder->setViewports(viewports, 2);
			encoder->setScissorRects(scissors, 2);
			encoder->drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			encoder->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
		}
		std::vector<uint32_t> layer0(96 * 96), layer1(96 * 96);
		layerTarget->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, 0, layer0.data(), 96 * 4, 96 * 96 * 4);
		layerTarget->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, 1, layer1.data(), 96 * 4, 96 * 96 * 4);
		report(std::count(layer0.begin(), layer0.end(), 0xff000000) == 96 * 96
			&& layer1[48 * 96 + 72] == 0xffff0000,
			"mesh layer and viewport outputs select layer one and viewport one");

		Indium::MeshRenderPipelineDescriptor dualDescriptor;
		dualDescriptor.meshFunction = more->newFunction("simpleTriangle");
		dualDescriptor.fragmentFunction = more->newFunction("shadeDual");
		dualDescriptor.colorAttachments.resize(2);
		dualDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		dualDescriptor.colorAttachments[1].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		dualDescriptor.depthAttachmentPixelFormat = Indium::PixelFormat::Depth32Float;
		auto dualPipeline = device->newRenderPipelineState(dualDescriptor);
		auto colorDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 96, 96, false);
		colorDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto color0 = device->newTexture(colorDescriptor);
		auto color1 = device->newTexture(colorDescriptor);
		auto depthDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 96, 96, false);
		depthDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto depth = device->newTexture(depthDescriptor);
		Indium::RenderPassDescriptor dualPass;
		dualPass.colorAttachments.resize(2);
		for (size_t i = 0; i < 2; ++i) {
			dualPass.colorAttachments[i].texture = i == 0 ? color0 : color1;
			dualPass.colorAttachments[i].loadAction = Indium::LoadAction::Clear;
			dualPass.colorAttachments[i].storeAction = Indium::StoreAction::Store;
		}
		dualPass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
		dualPass.depthAttachment->texture = depth;
		dualPass.depthAttachment->loadAction = Indium::LoadAction::Clear;
		dualPass.depthAttachment->storeAction = Indium::StoreAction::Store;
		Indium::DepthStencilDescriptor writeDepth;
		writeDepth.depthCompareFunction = Indium::CompareFunction::Always;
		writeDepth.depthWriteEnabled = true;
		{
			auto commands = scene.queue->commandBuffer();
			auto encoder = commands->renderCommandEncoder(dualPass);
			encoder->setRenderPipelineState(dualPipeline);
			encoder->setDepthStencilState(device->newDepthStencilState(writeDepth));
			encoder->setViewport({ 0, 0, 96, 96, 0, 1 });
			encoder->setScissorRect({ 96, 96, 0, 0 });
			encoder->drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			encoder->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
		}
		std::vector<uint32_t> first(96 * 96), second(96 * 96);
		std::vector<float> depths(96 * 96);
		color0->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, first.data(), 96 * 4);
		color1->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, second.data(), 96 * 4);
		depth->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, depths.data(), 96 * sizeof(float));
		report(first[48 * 96 + 48] == 0xff0000ff && second[48 * 96 + 48] == 0xffffff00
			&& depths[48 * 96 + 48] == 0.0f,
			"a mesh pipeline writes depth and two colour attachments");

		auto simplePipeline = morePipeline(more->newFunction("simpleTriangle"));
		auto expectedParallel = scene.draw(simplePipeline, false, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		auto passTextureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 96, 96, false);
		passTextureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto parallelTarget = device->newTexture(passTextureDescriptor);
		Indium::RenderPassDescriptor parallelPass;
		parallelPass.colorAttachments.resize(1);
		parallelPass.colorAttachments[0].texture = parallelTarget;
		parallelPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		parallelPass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		parallelPass.colorAttachments[0].clearColor = Indium::ClearColor(0, 0, 0, 0);
		{
			auto commands = scene.queue->commandBuffer();
			auto parallel = commands->parallelRenderCommandEncoder(parallelPass);
			auto encoder = parallel->renderCommandEncoder();
			encoder->setRenderPipelineState(simplePipeline);
			encoder->setViewport({ 0, 0, 96, 96, 0, 1 });
			encoder->setScissorRect({ 96, 96, 0, 0 });
			encoder->drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			encoder->endEncoding();
			parallel->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
		}
		std::vector<uint32_t> parallelImage(96 * 96);
		parallelTarget->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, parallelImage.data(), 96 * 4);
		report(parallelImage == expectedParallel, "a mesh pipeline draws through a parallel render encoder");

		auto mixedTarget = device->newTexture(passTextureDescriptor);
		Indium::RenderPassDescriptor mixedPass = parallelPass;
		mixedPass.colorAttachments[0].texture = mixedTarget;
		{
			auto commands = scene.queue->commandBuffer();
			auto encoder = commands->renderCommandEncoder(mixedPass);
			encoder->setViewport({ 0, 0, 96, 96, 0, 1 });
			encoder->setRenderPipelineState(ordinaryPipeline);
			encoder->setScissorRect({ 96, 32, 0, 0 });
			encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
			encoder->setRenderPipelineState(simplePipeline);
			encoder->setScissorRect({ 96, 32, 32, 0 });
			encoder->drawMeshThreadgroups({ 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
			encoder->setRenderPipelineState(ordinaryPipeline);
			encoder->setScissorRect({ 96, 32, 64, 0 });
			encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
			encoder->endEncoding();
			commands->commit();
			commands->waitUntilCompleted();
		}
		std::vector<uint32_t> mixedImage(96 * 96);
		mixedTarget->getBytes(Indium::Region::make2D(0, 0, 96, 96), 0, mixedImage.data(), 96 * 4);
		report(mixedImage[48 * 96 + 16] == 0xffff00ff && mixedImage[48 * 96 + 48] == 0xff0000ff
			&& mixedImage[48 * 96 + 80] == 0xffff00ff,
			"ordinary pipelines recover their state around a mesh pipeline in one encoder");
#endif

		auto threads = scene.draw(meshOnly, false, [](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreads({ 4, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(threads == direct, "drawMeshThreads rounds a divisible grid to the same groups");

		const uint32_t arguments[3] { 4, 1, 1 };
		auto indirect = device->newBuffer(arguments, sizeof(arguments), Indium::ResourceOptions::StorageModeShared);
		auto indirectImage = scene.draw(meshOnly, false, [&](Indium::RenderCommandEncoder& encoder) {
			encoder.drawMeshThreadgroups(indirect, 0, { 1, 1, 1 }, { 1, 1, 1 });
		});
		report(indirectImage == direct, "the indirect mesh draw matches the direct draw");

		bool refused = false;
		try {
			scene.draw(meshOnly, false, [](Indium::RenderCommandEncoder& encoder) {
				encoder.drawMeshThreads({ 3, 1, 1 }, { 1, 1, 1 }, { 2, 1, 1 });
			});
		} catch (const std::exception& exception) {
			refused = std::string(exception.what()).find("Partial mesh threadgroups") != std::string::npos;
		}
		report(refused, "a partially filled final mesh group is refused with a named error");
	} catch (const std::exception& exception) {
		std::printf("FAIL mesh pipeline exception: %s\n", exception.what());
		++failures;
	}
	polling = false;
	device->wakeupEventLoop();
	poll.join();
	device.reset();
	report(finishShaderModuleValidation(validator), "every Vulkan shader module passes spirv-val");
	Indium::finit();
	return failures ? 1 : 0;
}
