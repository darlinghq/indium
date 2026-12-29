// Copyright (C) 2026 Lubos Dolezel

#include "../air-function-test.hpp"
#include "texture-atomics.h"
#include "texture-atomics64.h"
#include "contention.hpp"
#include "operands.h"

#include <indium/device.private.hpp>
#include <indium/texture.private.hpp>

#include <indium/indium.hpp>

#include <algorithm>
#include <array>
#include <type_traits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <thread>
#include <vector>

namespace {

template<typename T>
bool run(Indium::Device* device, Indium::CommandQueue* queue, Indium::Library* library,
	const char* kernel, Indium::PixelFormat format, Indium::TextureType type) {
	constexpr size_t threads = 32;
	auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, threads, 2, false);
	descriptor.textureType = type;
	descriptor.arrayLength = type == Indium::TextureType::e2DArray || type == Indium::TextureType::e1DArray ? 2 : 1;
	descriptor.height = type == Indium::TextureType::e1D || type == Indium::TextureType::e1DArray
		|| type == Indium::TextureType::eTextureBuffer ? 1 : 2;
	descriptor.depth = type == Indium::TextureType::e3D ? 2 : 1;
	descriptor.usage = Indium::TextureUsage::ShaderAtomic;
	auto texture = type == Indium::TextureType::eTextureBuffer
		? device->newBuffer(threads * sizeof(T), Indium::ResourceOptions::StorageModeShared)->newTexture(descriptor, 0, threads * sizeof(T))
		: device->newTexture(descriptor);
	std::vector<T> input(threads);
	for (size_t i = 0; i < threads; ++i) {
		input[i] = static_cast<T>(i + 2);
		if constexpr (std::is_signed_v<T>) {
			if (i & 1) input[i] = -input[i];
		}
	}
	std::vector<T> poison(threads * 12, static_cast<T>(0xa5a5a5a5u));
	auto in = device->newBuffer(input.data(), input.size() * sizeof(input[0]), Indium::ResourceOptions::StorageModeShared);
	auto out = device->newBuffer(poison.data(), poison.size() * sizeof(poison[0]), Indium::ResourceOptions::StorageModeShared);
	auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
	auto commandBuffer = queue->commandBuffer();
	auto encoder = commandBuffer->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setTexture(texture, 0);
	encoder->setBuffer(out, 0, 0);
	encoder->setBuffer(in, 0, 1);
	encoder->dispatchThreadgroups(Indium::Size { 1, 1, 1 }, Indium::Size { threads, 1, 1 });
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<T> got(poison.size());
	std::memcpy(got.data(), out->contents(), got.size() * sizeof(got[0]));
	bool ok = true;
	for (size_t i = 0; i < threads && ok; ++i) {
		const T v = input[i];
		const T minimum = std::min(T { 0 }, v);
		const T maximum = std::max(minimum, v);
		const T compare = maximum == v;
		const T wanted[] { static_cast<T>(v + 1), static_cast<T>(v + 1), v,
			static_cast<T>(v + v), v, v, v, 0, minimum, maximum, compare, compare ? T { 5 } : maximum };
		for (size_t slot = 0; slot < 12; ++slot) {
			if (got[i * 12 + slot] != wanted[slot]) {
				std::printf("  %s thread %zu slot %zu: got %lld expected %lld\n", kernel, i, slot,
					static_cast<long long>(got[i * 12 + slot]), static_cast<long long>(wanted[slot]));
				ok = false;
				break;
			}
		}
	}
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", kernel);
	return ok;
}

void checkTextureOperands(AirTest::Device& gpu) {
	using namespace Indium;
	const std::string source(reinterpret_cast<const char*>(atomic_operands_ir), atomic_operands_ir_len);
	auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::R32Uint, 1, 1, false);
	descriptor.usage = TextureUsage::ShaderRead | TextureUsage::ShaderWrite | TextureUsage::ShaderAtomic;
	descriptor.resourceOptions = ResourceOptions::StorageModeShared;
	auto first = gpu.device->newTexture(descriptor), second = gpu.device->newTexture(descriptor);
	const auto region = Region::make2D(0, 0, 1, 1);
	for (const std::string name: { "array_atomic", "mixed_atomic", "helper_atomic", "heap_atomic" }) {
		std::shared_ptr<Library> library;
		try {
			library = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, { name });
		} catch (const std::exception& error) {
			std::string message = error.what();
			if ((name == "helper_atomic" && message.find("non-inlined helper") != message.npos)
				|| (name == "heap_atomic" && message.find("resource-heap argument buffer textures") != message.npos)) {
				std::printf("PASS %s refused: %s\n", name.c_str(), error.what());
				continue;
			}
			throw;
		}
		if (name == "heap_atomic") throw std::runtime_error("heap atomics unexpectedly translated");
		uint32_t initial = 23;
		first->replaceRegion(region, 0, &initial, sizeof(initial));
		second->replaceRegion(region, 0, &initial, sizeof(initial));
		auto result = gpu.device->newBuffer(2 * sizeof(initial), ResourceOptions::StorageModeShared);
		auto command = gpu.queue->commandBuffer();
		auto encoder = command->computeCommandEncoder();
		encoder->setComputePipelineState(gpu.device->newComputePipelineState(library->newFunction(name)));
		encoder->setTexture(first, 0);
		if (name == "array_atomic") encoder->setTexture(second, 1);
		encoder->setBuffer(result, 0, 0);
		encoder->dispatchThreadgroups({ 1, 1, 1 }, { 1, 1, 1 });
		encoder->endEncoding();
		gpu.complete(command);
		const auto* got = static_cast<const uint32_t*>(result->contents());
		uint32_t one, two;
		first->getBytes(region, 0, &one, sizeof(one));
		second->getBytes(region, 0, &two, sizeof(two));
		const bool correct = name == "array_atomic" ? got[0] == 23 && one == 23 && two == 30
			: name == "mixed_atomic" ? got[0] == 13 && got[1] == 20 && one == 20 : got[0] == 23 && one == 30;
		if (!correct) throw std::runtime_error(name + " texture readback differs");
		std::printf("PASS %s texture readback\n", name.c_str());
	}
}

bool check64(AirTest::Device& gpu) {
	using namespace Indium;
	auto privateDevice = std::dynamic_pointer_cast<PrivateDevice>(gpu.device);
	auto library = gpu.library(texture_atomics64_metallib, texture_atomics64_metallib_len);
	std::shared_ptr<ComputePipelineState> pipeline;
	bool hasAtomics = privateDevice->shaderCapabilityFeatures().shaderImageInt64Atomics;
	try {
		pipeline = gpu.device->newComputePipelineState(library->newFunction("a64"));
	} catch (const std::exception& error) {
		if (hasAtomics || std::string(error.what()).find("shaderImageInt64Atomics") == std::string::npos) throw;
		std::puts("PASS shaderImageInt64Atomics refusal");
	}
	if (bool(pipeline) != hasAtomics) return false;

	auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RG32Uint, 4, 1, false);
	descriptor.usage = TextureUsage::ShaderAtomic | TextureUsage::ShaderRead;
	descriptor.resourceOptions = ResourceOptions::StorageModeShared;
	std::shared_ptr<Texture> texture;
	try {
		texture = gpu.device->newTexture(descriptor);
	} catch (const std::exception& error) {
		if (hasAtomics || std::string(error.what()).find("R64_UINT does not support VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT") == std::string::npos) throw;
		std::puts("SKIP actual R64_UINT view creation: device has no R64_UINT storage image support");
		return true;
	}
	auto backing = std::dynamic_pointer_cast<PrivateTexture>(texture);
	if (!backing->imageIsMutableFormat() || !backing->atomic64ImageView()
		|| backing->pixelFormat() != PixelFormat::RG32Uint || !backing->fetchImageView()) return false;
	std::puts("PASS RG32Uint texture has an R64_UINT atomic view and a regular read view");

	if (!pipeline) return true;
	const std::array<uint64_t, 4> initial { 0, 0x200000000, 32, UINT64_MAX };
	const std::array<uint64_t, 4> input { 0x100000005, 0x100000007, 25, UINT64_MAX - 2 };
	const std::array<uint64_t, 4> expected { input[0], input[1] + 1, input[2] + 1, input[3] + 1 };
	texture->replaceRegion(Region::make2D(0, 0, 4, 1), 0, initial.data(), sizeof(initial));
	auto arguments = gpu.device->newBuffer(input.data(), sizeof(input), ResourceOptions::StorageModeShared);
	auto command = gpu.queue->commandBuffer();
	auto encoder = command->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setBuffer(arguments, 0, 1);
	encoder->setTexture(texture, 0);
	encoder->dispatchThreadgroups({ 1, 1, 1 }, { 4, 1, 1 });
	encoder->endEncoding();
	gpu.complete(command);
	std::array<uint64_t, 4> got {};
	texture->getBytes(Region::make2D(0, 0, 4, 1), 0, got.data(), sizeof(got));
	if (got != expected) return false;

	const std::string source(reinterpret_cast<const char*>(atomic_operands_ir), atomic_operands_ir_len);
	auto readLibrary = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, { "read_components" });
	auto colors = gpu.device->newBuffer(sizeof(expected), ResourceOptions::StorageModeShared);
	command = gpu.queue->commandBuffer();
	encoder = command->computeCommandEncoder();
	encoder->setComputePipelineState(gpu.device->newComputePipelineState(readLibrary->newFunction("read_components")));
	encoder->setBuffer(colors, 0, 0);
	encoder->setTexture(texture, 0);
	encoder->dispatchThreadgroups({ 1, 1, 1 }, { 4, 1, 1 });
	encoder->endEncoding();
	gpu.complete(command);
	std::puts("Read RG32Uint components in a uint shader after ulong atomics");
	return std::memcmp(colors->contents(), expected.data(), sizeof(expected)) == 0;
}

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		using namespace Indium;
		auto library = gpu.library(texture_atomics_metallib, texture_atomics_metallib_len);
		bool ok = true;
		for (const auto& shape: {
			AtomicTexture { "1d", "1d", "texture1d", TextureType::e1D, "i32 0", "i32" },
			AtomicTexture { "1d_array", "1d_array", "texture1d_array", TextureType::e1DArray, "i32 0, i32 0", "i32, i32" },
			AtomicTexture { "2d", "2d", "texture2d", TextureType::e2D, "<2 x i32> zeroinitializer, <2 x i32> zeroinitializer", "<2 x i32>, <2 x i32>" },
			AtomicTexture { "2d_array", "2d_array", "texture2d_array", TextureType::e2DArray, "<2 x i32> zeroinitializer, i32 0, <2 x i32> zeroinitializer", "<2 x i32>, i32, <2 x i32>" },
			AtomicTexture { "3d", "3d", "texture3d", TextureType::e3D, "<3 x i32> zeroinitializer, <3 x i32> zeroinitializer", "<3 x i32>, <3 x i32>" },
			AtomicTexture { "buffer", "buffer_1d", "texture_buffer", TextureType::eTextureBuffer, "i32 0", "i32" },
		}) {
			auto name = std::string("a_") + shape.suffix;
			ok = run<int32_t>(gpu.device.get(), gpu.queue.get(), library.get(), (name + "_int").c_str(), PixelFormat::R32Sint, shape.type) && ok;
			ok = run<uint32_t>(gpu.device.get(), gpu.queue.get(), library.get(), (name + "_uint").c_str(), PixelFormat::R32Uint, shape.type) && ok;
			checkContention<int32_t>(gpu, shape);
			checkContention<uint32_t>(gpu, shape);
		}
		bool namedError = false;
		try {
			auto descriptor = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA8Unorm, 4, 4, false);
			descriptor.usage = TextureUsage::ShaderAtomic;
			gpu.device->newTexture(descriptor);
		} catch (const std::exception& e) {
			namedError = std::string(e.what()).find("VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT") != std::string::npos;
		}
		if (!namedError) throw std::runtime_error("unsupported atomic texture format accepted");
		std::puts("PASS non-atomic format is refused with the Vulkan feature name");
		checkTextureOperands(gpu);
		ok = check64(gpu) && ok;
		if (!ok) throw std::runtime_error("texture atomics readback differs");
	});
}
