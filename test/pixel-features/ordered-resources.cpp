// Copyright (C) 2026 Lubos Dolezel
#include "../air-memcpy/module-builder.hpp"

#include <indium/device.private.hpp>
#include <indium/indium.hpp>
#include <iridium/iridium.hpp>

#include <llvm-c/IRReader.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {

constexpr size_t side = 8;
constexpr size_t triangles = 62;
constexpr char fragmentName[] = "update";

std::vector<uint8_t> readFile(const char* path) {
	std::ifstream input(path, std::ios::binary);
	if (!input) throw std::runtime_error(std::string("cannot read ") + path);
	return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
}

std::vector<uint8_t> assemble(const char* path) {
	LLVMContextRef context = LLVMContextCreate();
	LLVMMemoryBufferRef input;
	char* error = nullptr;
	if (LLVMCreateMemoryBufferWithContentsOfFile(path, &input, &error)) {
		std::string message(error);
		LLVMDisposeMessage(error);
		LLVMContextDispose(context);
		throw std::runtime_error(message);
	}
	LLVMModuleRef module;
	if (LLVMParseIRInContext(context, input, &module, &error)) {
		std::string message(error);
		LLVMDisposeMessage(error);
		LLVMContextDispose(context);
		throw std::runtime_error(message);
	}
	auto bitcode = LLVMWriteBitcodeToMemoryBuffer(module);
	const auto* first = reinterpret_cast<const uint8_t*>(LLVMGetBufferStart(bitcode));
	std::vector<uint8_t> bytes(first, first + LLVMGetBufferSize(bitcode));
	LLVMDisposeMemoryBuffer(bitcode);
	LLVMDisposeModule(module);
	LLVMContextDispose(context);
	return makeLibrary(bytes, fragmentName, 1);
}

void dump(const std::vector<uint8_t>& library, const char* entry, const std::string& path) {
	size_t size = 0;
	Iridium::OutputInfo info;
	std::string error;
	std::unique_ptr<void, decltype(&std::free)> module(
		Iridium::translateEntry(library.data(), library.size(), entry, size, info, &error), std::free);
	if (!module) throw std::runtime_error(error);
	std::ofstream out(path, std::ios::binary);
	if (!out.write(static_cast<const char*>(module.get()), size)) throw std::runtime_error("cannot write " + path);
}

std::shared_ptr<Indium::Library> load(Indium::Device& device, const std::vector<uint8_t>& bytes) {
	std::string error;
	auto library = device.newLibrary(bytes.data(), bytes.size(), &error);
	if (!library) throw std::runtime_error(error);
	return library;
}

void checkMissingFeature(Indium::PrivateDevice& device, const std::vector<uint8_t>& fixture,
	const std::vector<uint8_t>& metal) {
	// Model a driver without the memory model before either library is created.
	auto& features = const_cast<Indium::ShaderCapabilityFeatures&>(device.shaderCapabilityFeatures());
	const bool reported = features.vulkanMemoryModel;
	features.vulkanMemoryModel = false;
	auto library = load(device, metal);
	auto mixed = load(device, fixture);
	const bool supported = device.supportsRasterOrderGroups();
	std::string error, mixedError;
	const auto values = Indium::FunctionConstantValues {};
	const auto function = library->newFunction(fragmentName, values, &error);
	const auto ordered = mixed->newFunction("orderedBuffer", values, &mixedError);
	const auto ordinary = mixed->newFunction("tri", values, nullptr);
	features.vulkanMemoryModel = reported;
	if (supported || function || ordered || !ordinary || error.find("vulkanMemoryModel") == std::string::npos
		|| mixedError.find("vulkanMemoryModel") == std::string::npos) {
		throw std::runtime_error("expected vulkanMemoryModel refusal for ordered functions: " + error + " " + mixedError);
	}
	std::puts("PASS missing vulkanMemoryModel refuses ordered functions and leaves the ordinary vertex available");
}

void draw(Indium::Device& device, const std::shared_ptr<Indium::Function>& vertex,
	const std::shared_ptr<Indium::Function>& fragment) {
	using namespace Indium;
	constexpr std::array<float, 12> triangle { -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1 };
	std::array<float, triangle.size() * triangles> positions {};
	for (size_t i = 0; i < triangles; ++i) {
		std::copy(triangle.begin(), triangle.end(), positions.begin() + i * triangle.size());
	}
	std::array<float, side * side> pixels {};
	// The first array holds scalar counters. The second holds three-word records.
	std::array<uint32_t, side * side * 4> counts {};
	auto vertices = device.newBuffer(positions.data(), sizeof positions, ResourceOptions::StorageModeShared);
	auto buffer = device.newBuffer(counts.data(), sizeof counts, ResourceOptions::StorageModeShared);
	auto targetDescriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, side, side, false);
	targetDescriptor.usage = TextureUsage::RenderTarget;
	auto target = device.newTexture(targetDescriptor);
	auto imageDescriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::R32Float, side, side, false);
	imageDescriptor.usage = TextureUsage::ShaderRead | TextureUsage::ShaderWrite;
	auto image = device.newTexture(imageDescriptor);
	const auto region = Region::make2D(0, 0, side, side);
	image->replaceRegion(region, 0, pixels.data(), side * sizeof(float));

	RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = vertex;
	descriptor.fragmentFunction = fragment;
	descriptor.colorAttachments.emplace_back();
	descriptor.colorAttachments[0].pixelFormat = PixelFormat::RGBA8Unorm;
	auto pipeline = device.newRenderPipelineState(descriptor);
	if (!pipeline) throw std::runtime_error("could not create the ordered pipeline");

	RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = LoadAction::Clear;
	pass.colorAttachments[0].storeAction = StoreAction::Store;
	auto queue = device.newCommandQueue();
	auto command = queue->commandBuffer();
	auto encoder = command->renderCommandEncoder(pass);
	encoder->setRenderPipelineState(pipeline);
	encoder->setVertexBuffer(vertices, 0, 0);
	encoder->setFragmentBuffer(buffer, 0, 0);
	encoder->setFragmentTexture(image, 0);
	encoder->drawPrimitives(PrimitiveType::Triangle, 0, positions.size() / 4);
	encoder->endEncoding();
	command->commit();
	command->waitUntilCompleted();

	image->getBytes(region, 0, pixels.data(), side * sizeof(float));
	std::memcpy(counts.data(), buffer->contents(), sizeof counts);
	for (size_t i = 0; i < pixels.size(); ++i) {
		const auto* fields = counts.data() + pixels.size() + 3 * i;
		if (pixels[i] != 5 * triangles || counts[i] != triangles || fields[0] != 2 * triangles
			|| fields[1] != 3 * triangles || fields[2] != 4 * triangles) {
			std::fprintf(stderr, "pixel %zu: image %g, buffer %u %u %u %u\n",
				i, pixels[i], counts[i], fields[0], fields[1], fields[2]);
			throw std::runtime_error("ordered pixel was not updated by every triangle");
		}
	}
	std::puts("PASS 62 overlapping triangles updated every scalar, struct member and texel");
}

void run(Indium::PrivateDevice& device, const std::vector<uint8_t>& fixture, const std::vector<uint8_t>& metal) {
	checkMissingFeature(device, fixture, metal);
	auto library = load(device, metal);
	std::string error;
	auto fragment = library->newFunction(fragmentName, Indium::FunctionConstantValues {}, &error);
	if (!device.supportsRasterOrderGroups()) {
		if (fragment || (error.find("fragmentShaderPixelInterlock") == std::string::npos
			&& error.find("vulkanMemoryModel") == std::string::npos
			&& error.find("fragmentStoresAndAtomics") == std::string::npos)) {
			throw std::runtime_error("expected raster order group refusal, got: " + error);
		}
		std::printf("PASS ordered fragment refused: %s\n", error.c_str());
		return;
	}
	if (!fragment) throw std::runtime_error(error);
	auto vertex = load(device, fixture)->newFunction("tri");
	if (!vertex) throw std::runtime_error("fixture vertex function is unavailable");
	draw(device, vertex, fragment);
}

}

int main(int argc, char** argv) try {
	if (argc != 4) return 2;
	const auto metal = assemble(argv[1]);
	const auto fixture = readFile(argv[2]);
	const std::string out = argv[3];
	Indium::init(nullptr, 0, false);
	dump(metal, fragmentName, out + "/resources.spv");
	dump(fixture, "ordered", out + "/air-image.spv");
	dump(fixture, "orderedBuffer", out + "/air-buffer.spv");
	dump(fixture, "tri", out + "/air-vertex.spv");

	auto device = std::dynamic_pointer_cast<Indium::PrivateDevice>(Indium::createSystemDefaultDevice());
	if (!device) {
		std::puts("SKIP no Vulkan device");
		Indium::finit();
		return 77;
	}
	std::atomic<bool> polling { true };
	std::thread poll([&]() { while (polling) device->pollEvents(100000000); });
	int status = 0;
	try {
		run(*device, fixture, metal);
	} catch (const std::exception& e) {
		std::fprintf(stderr, "%s\n", e.what());
		status = 1;
	}
	polling = false;
	poll.join();
	device.reset();
	Indium::finit();
	return status;
} catch (const std::exception& e) {
	std::fprintf(stderr, "%s\n", e.what());
	return 1;
}
