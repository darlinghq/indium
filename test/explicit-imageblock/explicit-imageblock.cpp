// Copyright (C) 2026 Lubos Dolezel

#include <indium/indium.hpp>
#include <indium/device.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

using namespace Indium;

namespace {

using FloatTexel = std::array<float, 4>;

void check(bool valid, const char* message) {
	if (!valid) throw std::runtime_error(message);
}

void equal(float actual, float want, size_t index, float tolerance = 0) {
	if (!(std::abs(actual - want) <= tolerance)) {
		std::fprintf(stderr, "Component %zu: got %.9g, expected %.9g\n", index, actual, want);
		throw std::runtime_error("incorrect read-back value");
	}
}

void dispatch(Device& device, const std::shared_ptr<ComputePipelineState>& pipeline,
	Size groups, Size tile, const std::shared_ptr<Texture>& texture, const std::shared_ptr<Buffer>& buffer) {
	auto commands = device.newCommandQueue()->commandBuffer();
	auto encoder = commands->computeCommandEncoder();
	encoder->setComputePipelineState(pipeline);
	encoder->setImageblockSize(tile.width, tile.height);
	if (texture) encoder->setTexture(texture, 0);
	if (buffer) encoder->setBuffer(buffer, 0, 0);
	encoder->dispatchThreadgroups(groups, tile);
	encoder->endEncoding();
	commands->commit();
	commands->waitUntilCompleted();
}

void sharedPointer(Device& device, const std::shared_ptr<ComputePipelineState>& pipeline) {
	constexpr size_t width = 16, height = 8;
	auto desc = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA32Float, width, height, false);
	desc.usage = TextureUsage::ShaderWrite;
	auto texture = device.newTexture(desc);
	auto data = device.newBuffer(width * height * sizeof(FloatTexel), ResourceOptions::StorageModeShared);
	std::vector<FloatTexel> pixels(width * height);
	auto region = Region::make2D(0, 0, width, height);
	texture->replaceRegion(region, 0, pixels.data(), width * sizeof(FloatTexel));
	dispatch(device, pipeline, { 4, 2, 1 }, { 4, 4, 1 }, texture, data);
	texture->getBytes(region, 0, pixels.data(), width * sizeof(FloatTexel));
	const auto output = static_cast<const FloatTexel*>(data->contents());
	for (size_t y = 0; y < height; ++y) {
		for (size_t x = 0; x < width; ++x) {
			const auto i = y * width + x;
			const FloatTexel want { x / 16.0f, y / 16.0f, 0.5f, 1.0f };
			check(pixels[i] == want, "sharedPointer texture differs from its cell coordinate");
			check(output[i] == FloatTexel { want[0], want[1], want[2], static_cast<float>(x + 100 * y) },
				"sharedPointer buffer differs from its cell coordinate");
		}
	}
}

float half(float value) {
	return static_cast<float>(static_cast<_Float16>(value));
}

float halfUlp(float value) {
	const int exponent = value == 0 ? -14 : std::max(-14, std::ilogb(value));
	return std::ldexp(0.5f, exponent - 10);
}

float decodeSrgb(unsigned byte) {
	const double value = byte / 255.0;
	const double linear = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
	return half(static_cast<float>(std::nearbyint(linear * 4095) / 4095));
}

void pixelTypes(Device& device, const std::shared_ptr<ComputePipelineState>& pipeline, bool air) {
	auto data = device.newBuffer(4 * 4 * sizeof(FloatTexel), ResourceOptions::StorageModeShared);
	dispatch(device, pipeline, { 1, 1, 1 }, { 2, 2, 1 }, nullptr, data);
	const auto output = static_cast<const FloatTexel*>(data->contents());
	const float unorm = 49151 / 65535.0f;
	const float snorm = 16384 / 32767.0f;
	const float signed8 = half(-32 / 127.0f);
	const float rgb10 = half(205 / 1023.0f);
	// The stores round to these fields. The sRGB bytes encode the decoded UNORM values.
	const std::array<FloatTexel, 4> expected {{
		{ half(77 / 255.0f), half(51 / 255.0f), half(179 / 255.0f), 16384 / 65535.0f },
		{ half(25 / 255.0f) + decodeSrgb(88), half(102 / 255.0f) + decodeSrgb(170),
			half(153 / 255.0f) + decodeSrgb(203), 2.0f },
		{ 4 + rgb10, 4 + rgb10, 4 + rgb10, half(1 / 3.0f) },
		{ unorm - snorm + signed8, unorm + snorm + signed8, unorm + signed8, unorm + signed8 },
	}};
	// Lavapipe may keep excess precision when AIR widens a half unpack to float.
	// Allow half a binary16 ULP per unpacked half that contributes to each result.
	const std::array<FloatTexel, 4> tolerance {{
		{ halfUlp(expected[0][0]), halfUlp(expected[0][1]), halfUlp(expected[0][2]), 0 },
		{ halfUlp(25 / 255.0f) + halfUlp(decodeSrgb(88)), halfUlp(102 / 255.0f) + halfUlp(decodeSrgb(170)),
			halfUlp(153 / 255.0f) + halfUlp(decodeSrgb(203)), 0 },
		{ halfUlp(rgb10), halfUlp(rgb10), halfUlp(rgb10), halfUlp(expected[2][3]) },
		{ halfUlp(signed8), halfUlp(signed8), halfUlp(signed8), halfUlp(signed8) },
	}};
	for (size_t i = 0; i < 16; ++i) {
		for (size_t channel = 0; channel < 4; ++channel) {
			equal(output[i][channel], expected[i % 4][channel], i * 4 + channel,
				air ? std::max(0.000001f, tolerance[i % 4][channel]) : 0.000001f);
		}
	}
}

template<typename T, typename Expected>
void readTexture(Device& device, const std::shared_ptr<ComputePipelineState>& pipeline,
	const TextureDescriptor& descriptor, size_t layers, Expected expected, unsigned halfChannels = 0) {
	using Texel = std::array<T, 4>;
	auto texture = device.newTexture(descriptor);
	const auto row = descriptor.width * sizeof(Texel);
	const auto plane = row * descriptor.height;
	const Texel untouched { 7, 7, 7, 7 };
	std::vector<Texel> pixels(descriptor.width * descriptor.height * descriptor.depth, untouched);
	const Region region { { 0, 0, 0 }, { descriptor.width, descriptor.height, descriptor.depth } };
	for (size_t slice = 0; slice < layers; ++slice) {
		texture->replaceRegion(region, 0, slice, pixels.data(), row, plane);
	}
	dispatch(device, pipeline, { 1, 1, 1 }, { 2, 2, 1 }, texture, nullptr);
	for (size_t slice = 0; slice < layers; ++slice) {
		texture->getBytes(region, 0, slice, pixels.data(), row, plane);
		for (size_t z = 0; z < descriptor.depth; ++z) {
			for (size_t y = 0; y < descriptor.height; ++y) {
				for (size_t x = 0; x < descriptor.width; ++x) {
					const auto i = (z * descriptor.height + y) * descriptor.width + x;
					const auto want = expected(x, y, z, slice, untouched);
					bool matches = pixels[i] == want;
					if constexpr (std::is_same_v<T, float>) {
						if (!matches && halfChannels && want != untouched) {
							matches = true;
							for (unsigned channel = 0; channel < 4; ++channel) {
								// The store to the float texture can keep excess precision from the half unpack.
								const float tolerance = channel < halfChannels ? halfUlp(want[channel]) : 0;
								matches &= std::abs(pixels[i][channel] - want[channel]) <= tolerance;
							}
						}
					}
					if (!matches) {
						std::fprintf(stderr, "Texel %zu,%zu,%zu in slice %zu\n", x, y, z, slice);
						for (size_t channel = 0; channel < 4; ++channel) {
							std::fprintf(stderr, "  %.9g != %.9g\n", double(pixels[i][channel]), double(want[channel]));
						}
						throw std::runtime_error("incorrect slice destination");
					}
				}
			}
		}
	}
}

template<typename T>
void integerSlice(Device& device, const std::shared_ptr<ComputePipelineState>& pipeline,
	TextureDescriptor descriptor, PixelFormat format, unsigned channels, int64_t first) {
	descriptor.pixelFormat = format;
	readTexture<T>(device, pipeline, descriptor, 1, [&](size_t x, size_t y, size_t, size_t, auto untouched) {
		if (x >= 2 || y >= 2) return untouched;
		std::array<T, 4> value { 0, 0, 0, 1 };
		for (unsigned i = 0; i < channels; ++i) {
			value[i] = static_cast<T>(first + static_cast<int64_t>(1 + x + 2 * y + i));
		}
		return value;
	});
}

void slice(Device& device, const std::shared_ptr<ComputePipelineState>& pipeline, std::string_view form, bool air) {
	auto desc = TextureDescriptor::texture2DDescriptor(PixelFormat::RGBA32Float, 8, 8, false);
	desc.usage = TextureUsage::ShaderWrite;
	const bool pixel = form.substr(0, 6) == "pixel-" || form == "s_r8unorm_half"
		|| form == "s_rgba8unorm_half4" || form == "s_rgb10a2_half4";
	const auto format = form.substr(0, 6) == "pixel-" ? form.substr(6) : form.substr(2, form.find('_', 2) - 2);
	const bool signedPixels = pixel && format.find("snorm") != std::string_view::npos;
	const bool widePixels = pixel && format.find("16") != std::string_view::npos;
	const bool miniFloats = format == "rg11b10f" || format == "rgb9e5";
	unsigned channels = form == "s_half" || form == "s_float" ? 1 : form == "s_half2" || form == "s_float2" ? 2 : 4;
	if (pixel) {
		channels = miniFloats ? 3 : format.substr(0, 4) == "rgba" || format.substr(0, 5) == "srgba"
			|| format == "rgb10a2" ? 4 : format.substr(0, 2) == "rg" ? 2 : 1;
	}
	if (form == "s_int") return integerSlice<int32_t>(device, pipeline, desc, PixelFormat::RGBA32Sint, 1, -100);
	if (form == "s_uint4") return integerSlice<uint32_t>(device, pipeline, desc, PixelFormat::RGBA32Uint, 4, 0x80000000);
	if (form == "s_short2") return integerSlice<int16_t>(device, pipeline, desc, PixelFormat::RGBA16Sint, 2, -30000);
	if (form == "s_ushort") return integerSlice<uint16_t>(device, pipeline, desc, PixelFormat::RGBA16Uint, 1, 60000);

	if (form.substr(0, 8) == "integer-") {
		auto scalar = form.substr(8);
		unsigned width = scalar.back() == '2' || scalar.back() == '4' ? scalar.back() - '0' : 1;
		if (width != 1) scalar.remove_suffix(1);
		if (scalar == "int") return integerSlice<int32_t>(device, pipeline, desc, PixelFormat::RGBA32Sint, width, -100);
		if (scalar == "uint") return integerSlice<uint32_t>(device, pipeline, desc, PixelFormat::RGBA32Uint, width, 0x80000000);
		if (scalar == "short") return integerSlice<int16_t>(device, pipeline, desc, PixelFormat::RGBA16Sint, width, -30000);
		if (scalar == "ushort") return integerSlice<uint16_t>(device, pipeline, desc, PixelFormat::RGBA16Uint, width, 60000);
	}

	size_t layers = 1, toLayer = 0, toX = 0, toY = 0, columns = 2;
	const bool linear = form == "s_d1" || form == "s_d1array";
	if (linear) {
		desc.textureType = form == "s_d1" ? TextureType::e1D : TextureType::e1DArray;
		desc.height = 1;
		layers = desc.arrayLength = form == "s_d1" ? 1 : 3;
		toLayer = form == "s_d1" ? 0 : 1;
	} else if (form == "s_array" || form == "s_arrayshort") {
		desc.textureType = TextureType::e2DArray;
		layers = desc.arrayLength = 3;
		toLayer = 2;
	} else if (form == "s_cube") {
		desc.textureType = TextureType::eCube;
		layers = 6;
		toLayer = 1;
	} else if (form == "s_d3") {
		desc.textureType = TextureType::e3D;
		desc.depth = 2;
	} else if (form == "s_rw") {
		desc.usage = TextureUsage::ShaderRead | TextureUsage::ShaderWrite;
	} else if (form == "s_size") {
		toX = 3;
		toY = 5;
		columns = 1;
	} else if (form == "s_short") {
		toX = 3;
		toY = 5;
	}
	readTexture<float>(device, pipeline, desc, layers, [&](size_t x, size_t y, size_t z, size_t layer, FloatTexel untouched) {
		if (layer != toLayer || z || x < toX || y < toY) return untouched;
		const size_t dx = x - toX;
		const size_t dy = y - toY;
		if (linear ? dx >= 4 : dx >= columns || dy >= 2) return untouched;
		const float seed = 1 + dx + 2 * dy;
		FloatTexel value { 0, 0, 0, 1 };
		for (unsigned i = 0; i < channels; ++i) {
			if (pixel && !miniFloats) {
				const float maximum = format == "rgb10a2" ? (i == 3 ? 3 : 1023)
					: widePixels ? (signedPixels ? 32767 : 65535) : signedPixels ? 127 : 255;
				const float component = format == "srgba8unorm" ? static_cast<int>(seed) % 2
					: seed * (signedPixels ? -0.125f : 0.125f);
				const float decoded = std::nearbyint(component * maximum) / maximum;
				value[i] = widePixels ? decoded : half(decoded);
			} else {
				value[i] = pixel ? seed * 0.125f : seed + i;
			}
		}
		return value;
	}, air && pixel && !miniFloats && !widePixels ? channels : 0);
}

LibraryReflection sourceReflection(int argc, char** argv, const std::string& entry) {
	check(argc >= 8 && (argc - 8) % 4 == 0, "missing source reflection");
	FunctionReflection function;
	function.functionType = FunctionType::Kernel;
	function.imageblock = FunctionReflection::ImageblockInfo {
		static_cast<uint32_t>(std::stoul(argv[3])), static_cast<uint32_t>(std::stoul(argv[4])),
		static_cast<uint32_t>(std::stoul(argv[5])), std::stoul(argv[6]), std::stoul(argv[7]),
	};
	for (int i = 8; i < argc; i += 4) {
		BindingDescriptor binding;
		binding.type = std::string_view(argv[i]) == "Buffer" ? BindingType::Buffer : BindingType::Texture;
		binding.index = std::stoul(argv[i + 1]);
		binding.internalIndex = std::stoul(argv[i + 2]);
		binding.textureAccessType = std::string_view(argv[i + 3]) == "ReadWrite"
			? TextureAccessType::ReadWrite : TextureAccessType::Write;
		if (binding.type == BindingType::Texture) function.textureFlags = FunctionReflection::TextureFlags { 0, 32, 0, 16 };
		function.bindings.push_back(binding);
	}
	LibraryReflection reflection;
	reflection.functions.emplace(entry, std::move(function));
	return reflection;
}

void run(Device& device, int argc, char** argv) {
	const std::string_view form = argv[1];
	const std::string entry = form == "ibshared" ? "sharedPointer" : form == "ibtypes" ? "pixelTypes" : "f";
	std::ifstream input(argv[2], std::ios::binary);
	std::vector<char> code((std::istreambuf_iterator<char>(input)), {});
	check(!code.empty(), "missing fixture");
	std::string error;
	auto library = argc == 3 ? device.newLibrary(code.data(), code.size(), &error)
		: device.newLibrary(code.data(), code.size(), sourceReflection(argc, argv, entry), &error);
	if (form.substr(0, 8) == "refused:") {
		check(!library && error.find(form.substr(8)) != std::string::npos, error.c_str());
		return;
	}
	check(library != nullptr, error.c_str());
	auto function = library->newFunction(entry);
	check(function != nullptr, "missing entry point");
	auto pipeline = device.newComputePipelineState(function);
	if (form == "ibshared") sharedPointer(device, pipeline);
	else if (form == "ibtypes") pixelTypes(device, pipeline, argc == 3);
	else slice(device, pipeline, form, argc == 3);
}

struct RestoreQuery {
	void*& pointer;
	void* original;
	~RestoreQuery() { pointer = original; }
};

PFN_vkGetPhysicalDeviceFeatures2 getPhysicalDeviceFeatures;

VKAPI_ATTR void VKAPI_CALL featuresWithoutFloat16(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
	getPhysicalDeviceFeatures(device, features);
	for (auto* next = static_cast<VkBaseOutStructure*>(features->pNext); next; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
			reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(next)->shaderFloat16 = VK_FALSE;
		}
	}
}

void checkMissingFloat16(PrivateDevice& realDevice, const char* path) {
	auto& query = DynamicVK::vkGetPhysicalDeviceFeatures2;
	check(query.isAvailable(), "missing vkGetPhysicalDeviceFeatures2");
	getPhysicalDeviceFeatures = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(query.pointer);
	RestoreQuery restore { query.pointer, query.pointer };
	query.pointer = reinterpret_cast<void*>(featuresWithoutFloat16);
	auto device = std::make_shared<PrivateDevice>(realDevice.physicalDevice());
	std::ifstream input(path, std::ios::binary);
	std::vector<char> code((std::istreambuf_iterator<char>(input)), {});
	std::string error;
	auto library = device->newLibrary(code.data(), code.size(), &error);
	check(library != nullptr, error.c_str());
	auto function = library->newFunction("sharedPointer");
	try {
		device->newComputePipelineState(function);
	} catch (const std::invalid_argument& failure) {
		check(std::string_view(failure.what()).find("shaderFloat16") != std::string_view::npos, failure.what());
		return;
	}
	throw std::runtime_error("imageblock pipeline unexpectedly works without shaderFloat16");
}

PFN_vkGetPhysicalDeviceFormatProperties2 getPhysicalDeviceFormatProperties;

VKAPI_ATTR void VKAPI_CALL formatWithoutFormatlessWrite(VkPhysicalDevice device, VkFormat format,
	VkFormatProperties2* properties) {
	getPhysicalDeviceFormatProperties(device, format, properties);
	if (format != VK_FORMAT_R32G32B32A32_SFLOAT) return;
	for (auto* next = static_cast<VkBaseOutStructure*>(properties->pNext); next; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
			auto formats = reinterpret_cast<VkFormatProperties3*>(next);
			formats->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
			formats->linearTilingFeatures &= ~VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
		}
	}
}

void checkMissingStorageWriteFlag(Device& device, const char* path) {
	std::ifstream input(path, std::ios::binary);
	std::vector<char> code((std::istreambuf_iterator<char>(input)), {});
	std::string error;
	auto library = device.newLibrary(code.data(), code.size(), &error);
	check(library != nullptr, error.c_str());
	auto pipeline = device.newComputePipelineState(library->newFunction("sharedPointer"));
	auto& query = DynamicVK::vkGetPhysicalDeviceFormatProperties2;
	check(query.isAvailable(), "missing vkGetPhysicalDeviceFormatProperties2");
	RestoreQuery restore { query.pointer, query.pointer };
	getPhysicalDeviceFormatProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties2>(query.pointer);
	query.pointer = reinterpret_cast<void*>(formatWithoutFormatlessWrite);
	try {
		sharedPointer(device, pipeline);
	} catch (const std::invalid_argument& failure) {
		check(std::string_view(failure.what()).find("VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT")
			!= std::string_view::npos, failure.what());
		return;
	}
	throw std::runtime_error("imageblock dispatch unexpectedly works without formatless storage writes");
}

int report(Device& device, int argc, char** argv) {
	try {
		if (std::string_view(argv[1]) == "--without-float16") {
			checkMissingFloat16(dynamic_cast<PrivateDevice&>(device), argv[2]);
		} else if (std::string_view(argv[1]) == "--without-formatless-write") {
			checkMissingStorageWriteFlag(device, argv[2]);
		} else {
			run(device, argc, argv);
		}
		std::printf("PASS %s from %s\n", argv[1], argv[2]);
		return 0;
	} catch (const std::exception& failure) {
		std::fprintf(stderr, "FAIL %s from %s: %s\n", argv[1], argv[2], failure.what());
		return 1;
	}
}

}

int main(int argc, char** argv) {
	if (argc < 3) return 2;
	Indium::init(nullptr, 0, false);
	int result = 0;
	{
		auto device = Indium::createSystemDefaultDevice();
		if (!device) {
			result = 77;
		} else {
			std::atomic<bool> polling { true };
			std::thread events([&] { while (polling) device->pollEvents(100000000); });
			if (std::string_view(argv[1]) == "--batch") {
				std::vector<char*> arguments { argv[0] };
				for (int i = 2; i < argc; ++i) {
					if (std::string_view(argv[i]) == "--") {
						if (arguments.size() < 3) {
							result = 2;
							break;
						}
						result |= report(*device, static_cast<int>(arguments.size()), arguments.data());
						arguments.resize(1);
					} else {
						arguments.push_back(argv[i]);
					}
				}
				if (arguments.size() != 1) result = 2;
			} else {
				result = report(*device, argc, argv);
			}
			polling = false;
			events.join();
		}
	}
	Indium::finit();
	return result;
}
