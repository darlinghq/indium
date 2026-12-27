// Copyright (C) 2026 Lubos Dolezel
//
// Arrays of textures and samplers as arguments of functions translated from AIR: which element each index reaches, the
// elements nothing is bound to, and writes. See README.md.

#include "resource-arrays.h"

#include <indium/indium.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Indium::PixelFormat;
using Indium::TextureUsage;

constexpr size_t size = 8;
constexpr float color[4] = { 0.25f, 0.6f, 0.002f, 0.4f };

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

float encoded(float linear) {
	return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1 / 2.4f) - 0.055f;
}

struct Context {
	std::shared_ptr<Indium::Device> device;
	std::shared_ptr<Indium::CommandQueue> queue;
	std::shared_ptr<Indium::Library> library;

	std::shared_ptr<Indium::Texture> texture(PixelFormat format, size_t width, bool mipmapped, TextureUsage usage) {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, width, width, mipmapped);
		descriptor.usage = usage;
		return device->newTexture(descriptor);
	}

	// a texture whose texels are all (red, 0, 0, 1)
	std::shared_ptr<Indium::Texture> solid(float red, size_t width = size) {
		auto result = texture(PixelFormat::RGBA32Float, width, false, TextureUsage::ShaderRead);
		std::vector<float> texels;
		for (size_t i = 0; i < width * width; ++i) {
			texels.insert(texels.end(), { red, 0, 0, 1 });
		}
		result->replaceRegion(Indium::Region::make2D(0, 0, width, width), 0, texels.data(), width * 4 * sizeof(float));
		return result;
	}

	template<typename T>
	std::shared_ptr<Indium::Buffer> buffer(const T& value) {
		auto result = device->newBuffer(sizeof(value), Indium::ResourceOptions::StorageModeShared);
		std::memcpy(result->contents(), &value, sizeof(value));
		return result;
	}

	std::shared_ptr<Indium::SamplerState> sampler(Indium::SamplerAddressMode mode) {
		Indium::SamplerDescriptor descriptor;
		descriptor.sAddressMode = mode;
		return device->newSamplerState(descriptor);
	}

	void dispatch(const char* kernel, size_t extent, const std::function<void(Indium::ComputeCommandEncoder&)>& bind) {
		auto pipeline = device->newComputePipelineState(library->newFunction(kernel));
		if (!pipeline) {
			throw std::runtime_error(std::string("no pipeline for ") + kernel);
		}
		auto commandBuffer = queue->commandBuffer();
		auto encoder = commandBuffer->computeCommandEncoder();
		encoder->setComputePipelineState(pipeline);
		bind(*encoder);
		encoder->dispatchThreadgroups(Indium::Size { extent, extent, 1 }, Indium::Size { 1, 1, 1 });
		encoder->endEncoding();
		commandBuffer->commit();
		commandBuffer->waitUntilCompleted();
	}

	// what a kernel writes to its buffer 1, the first component of each element of `stride` floats
	std::vector<float> results(const char* kernel, size_t count, size_t stride, const std::function<void(Indium::ComputeCommandEncoder&)>& bind) {
		auto out = buffer(std::array<float, 64> {});
		dispatch(kernel, 1, [&](auto& encoder) {
			encoder.setBuffer(out, 0, 1);
			bind(encoder);
		});
		std::vector<float> values;
		for (size_t i = 0; i < count; ++i) {
			values.push_back(static_cast<const float*>(out->contents())[i * stride]);
		}
		return values;
	}
};

void expect(const std::vector<float>& got, const std::vector<float>& want, const std::string& what) {
	bool ok = got.size() == want.size();
	for (size_t i = 0; ok && i < got.size(); ++i) {
		ok = std::fabs(got[i] - want[i]) < 0.001f;
	}
	if (!ok) {
		for (size_t i = 0; i < got.size(); ++i) {
			std::printf("  value %zu: %g, expected %g\n", i, got[i], want[i]);
		}
	}
	report(ok, what);
}

// every texel of the level is the colour as `texture` stores it, or nothing was written
void expectWritten(const std::shared_ptr<Indium::Texture>& texture, size_t level, bool written, bool srgb, const std::string& what) {
	const size_t extent = size >> level;
	std::vector<uint8_t> bytes(extent * extent * 4);
	texture->getBytes(Indium::Region::make2D(0, 0, extent, extent), level, bytes.data(), extent * 4);
	for (size_t i = 0; i < bytes.size(); ++i) {
		const size_t channel = i % 4;
		const float want = !written ? 0 : 255 * (srgb && channel < 3 ? encoded(color[channel]) : color[channel]);
		if (std::fabs(bytes[i] - want) > 1.01f) {
			std::printf("  texel %zu channel %zu: %u, expected %.1f\n", i / 4, channel, bytes[i], want);
			report(false, what);
			return;
		}
	}
	report(true, what);
}

void read(Context& context) {
	auto clamp = context.sampler(Indium::SamplerAddressMode::ClampToEdge);
	auto repeat = context.sampler(Indium::SamplerAddressMode::Repeat);

	std::vector<std::shared_ptr<Indium::Texture>> textures;
	for (size_t i = 0; i < 7; ++i) {
		textures.push_back(context.solid(i + 1));
	}
	for (uint32_t index = 0; index < 4; ++index) {
		auto indexBuffer = context.buffer(index);
		auto values = context.results("sample_elements", 4, 4, [&](auto& encoder) {
			for (size_t i = 0; i < textures.size(); ++i) {
				encoder.setTexture(textures[i], i);
			}
			encoder.setSamplerState(clamp, 0);
			encoder.setBuffer(indexBuffer, 0, 0);
		});
		// the array takes the texture indices 2 to 5
		expect(values, { 1, 4, 3.0f + index, 7 }, "a kernel samples element " + std::to_string(index) + ", the ones at constant indices and the textures around the array");
	}

	std::vector<std::shared_ptr<Indium::Texture>> largeTextures;
	for (size_t i = 0; i < 31; ++i) {
		largeTextures.push_back(context.solid(i + 1));
	}
	auto largeIndex = context.buffer(uint32_t { 7 });
	expect(context.results("large_elements", 2, 4, [&](auto& encoder) {
		for (size_t i = 0; i < largeTextures.size(); ++i) {
			encoder.setTexture(largeTextures[i], i);
		}
		encoder.setBuffer(largeIndex, 0, 0);
	}), { 8, 31 }, "a kernel reads dynamic and constant elements of a 31-texture array");

	// element i is at texture index 1 + i; nothing is bound to element 2
	auto narrow = context.solid(0.5f, 4);
	expect(context.results("read_elements", 4, 1, [&](auto& encoder) {
		encoder.setTexture(textures[6], 0);
		encoder.setTexture(context.solid(0.25f, 2), 1);
		encoder.setTexture(narrow, 2);
		encoder.setTexture(textures[1], 4);
	}), { 2.25f, 4.5f, -1, size + 2.0f }, "a kernel reads the elements in a loop and finds the one without a texture");

	const float edge[2 * 2 * 4] = { 1, 0, 0, 1, 2, 0, 0, 1, 1, 0, 0, 1, 2, 0, 0, 1 };
	auto halves = context.texture(PixelFormat::RGBA32Float, 2, false, TextureUsage::ShaderRead);
	halves->replaceRegion(Indium::Region::make2D(0, 0, 2, 2), 0, edge, 2 * 4 * sizeof(float));
	for (uint32_t index = 0; index < 2; ++index) {
		auto indexBuffer = context.buffer(index);
		expect(context.results("sampler_elements", 2, 4, [&](auto& encoder) {
			encoder.setTexture(halves, 0);
			encoder.setSamplerState(clamp, 0);
			encoder.setSamplerState(clamp, 1);
			encoder.setSamplerState(repeat, 2);
			encoder.setBuffer(indexBuffer, 0, 0);
		}), { index == 0 ? 2.0f : 1.0f, 1 }, "a kernel samples through sampler " + std::to_string(index) + " of an array and through sampler 1");
	}

	auto largeSamplerIndex = context.buffer(uint32_t { 15 });
	expect(context.results("large_sampler_elements", 2, 4, [&](auto& encoder) {
		encoder.setTexture(halves, 0);
		for (size_t i = 0; i < 16; ++i) {
			encoder.setSamplerState(i == 15 ? repeat : clamp, i);
		}
		encoder.setBuffer(largeSamplerIndex, 0, 0);
	}), { 1, 2 }, "a kernel samples dynamic and constant elements of a 16-sampler array");

	for (uint32_t index = 0; index < 3; ++index) {
		auto indexBuffer = context.buffer(index);
		expect(context.results("copied_elements", 2, 4, [&](auto& encoder) {
			for (size_t i = 0; i < 5; ++i) {
				encoder.setTexture(textures[i], i);
			}
			encoder.setSamplerState(clamp, 0);
			encoder.setBuffer(indexBuffer, 0, 0);
		}), { 0.5f * (3 + index), 2 }, "a kernel samples element " + std::to_string(index) + " of a local copy of the arrays");
	}

	// a fragment function samples another element in each column
	Indium::RenderPipelineDescriptor pipelineDescriptor {};
	pipelineDescriptor.vertexFunction = context.library->newFunction("cover_array");
	pipelineDescriptor.fragmentFunction = context.library->newFunction("columns");
	pipelineDescriptor.colorAttachments.emplace_back();
	pipelineDescriptor.colorAttachments[0].pixelFormat = PixelFormat::RGBA32Float;
	auto pipeline = context.device->newRenderPipelineState(pipelineDescriptor);
	auto target = context.texture(PixelFormat::RGBA32Float, size, false, TextureUsage::RenderTarget);
	Indium::RenderPassDescriptor pass {};
	pass.colorAttachments.emplace_back();
	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
	pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
	auto commandBuffer = context.queue->commandBuffer();
	auto encoder = commandBuffer->renderCommandEncoder(pass);
	encoder->setRenderPipelineState(pipeline);
	encoder->setVertexTexture(context.solid(0.5f), 7);
	for (size_t i = 0; i < 4; ++i) {
		encoder->setFragmentTexture(textures[i], i);
	}
	encoder->setFragmentSamplerState(clamp, 0);
	encoder->setScissorRect(Indium::ScissorRect { size, size / 2, 0, 0 });
	encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	encoder->setFragmentTexture(context.solid(9), 1);
	encoder->setScissorRect(Indium::ScissorRect { size, size / 2, size / 2, 0 });
	encoder->drawPrimitives(Indium::PrimitiveType::Triangle, 0, 3);
	encoder->endEncoding();
	commandBuffer->commit();
	commandBuffer->waitUntilCompleted();
	std::vector<float> texels(size * size * 4);
	target->getBytes(Indium::Region::make2D(0, 0, size, size), 0, texels.data(), size * 4 * sizeof(float));
	std::vector<float> got, want;
	for (size_t i = 0; i < size * size; ++i) {
		got.push_back(texels[i * 4]);
		const size_t column = i % size;
		want.push_back(column >= size / 2 && column % 4 == 1 ? 9 : column % 4 + 1);
	}
	expect(got, want, "vertex and fragment arrays work, and one fragment element can be rebound between draws");
}

void write(Context& context) {
	auto colorBuffer = context.buffer(color);
	constexpr size_t first = 30;
	// the element in the middle has an sRGB format: the texture indices are in two words of the per-draw flags
	const PixelFormat formats[] = { PixelFormat::RGBA8Unorm, PixelFormat::RGBA8Unorm_sRGB, PixelFormat::RGBA8Unorm };
	for (uint32_t sets = 0; sets < 2; ++sets) {
		for (uint32_t index = 0; index < 3; ++index) {
			for (uint32_t level: { 0u, 2u }) {
				std::vector<std::shared_ptr<Indium::Texture>> textures;
				std::vector<bool> srgb;
				for (size_t i = 0; i < 3; ++i) {
					// and then the other way around
					auto format = sets == 0 ? formats[i] : formats[(i + 1) % 2];
					srgb.push_back(format == PixelFormat::RGBA8Unorm_sRGB);
					textures.push_back(context.texture(format, size, true, TextureUsage::ShaderRead | TextureUsage::ShaderWrite));
					const std::vector<uint8_t> zeros(size * size * 4);
					for (size_t clear = 0; clear < 3; ++clear) {
						textures[i]->replaceRegion(Indium::Region::make2D(0, 0, size >> clear, size >> clear), clear, zeros.data(), (size >> clear) * 4);
					}
				}
				auto indexBuffer = context.buffer(index);
				auto levelBuffer = context.buffer(level);
				context.dispatch(level == 0 ? "write_element" : "write_level", size >> level, [&](auto& encoder) {
					for (size_t i = 0; i < 3; ++i) {
						encoder.setTexture(textures[i], first + i);
					}
					encoder.setBuffer(colorBuffer, 0, 0);
					encoder.setBuffer(indexBuffer, 0, 1);
					encoder.setBuffer(levelBuffer, 0, 2);
				});
				for (size_t i = 0; i < 3; ++i) {
					for (size_t other: { 0u, 1u, 2u }) {
						bool written = i == index && other == level;
						expectWritten(textures[i], other, written, srgb[i], "element " + std::to_string(i) + (srgb[i] ? " (sRGB)" : "") + ", level " + std::to_string(other)
							+ (written ? " is" : " is not") + " written by a kernel that writes level " + std::to_string(level) + " of element " + std::to_string(index));
					}
				}
			}
		}
	}

	for (auto format: { PixelFormat::RGBA8Unorm, PixelFormat::RGBA8Unorm_sRGB }) {
		auto last = context.texture(format, size, false, TextureUsage::ShaderRead | TextureUsage::ShaderWrite);
		context.dispatch("write_last", size, [&](auto& encoder) {
			encoder.setTexture(last, first + 2);
			encoder.setBuffer(colorBuffer, 0, 0);
		});
		expectWritten(last, 0, true, format == PixelFormat::RGBA8Unorm_sRGB, format == PixelFormat::RGBA8Unorm ? "the last element is written, with nothing bound to the others" : "and so is an sRGB one");
	}
}

}

int main() {
	Indium::init(nullptr, 0, getenv("INDIUM_TEST_VALIDATION") != nullptr);

	{
		if (Indium::copyAllDevices().empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		Context context;
		context.device = Indium::createSystemDefaultDevice();
		std::printf("device: %s\n", context.device->name().c_str());
		// the bounded wait lets the thread see the flag even if the wakeup comes before it waits
		std::atomic<bool> keepPollingDevice { true };
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				context.device->pollEvents(100000000);
			}
		});
		context.queue = context.device->newCommandQueue();
		context.library = context.device->newLibrary(resource_arrays_metallib, resource_arrays_metallib_len);
		report(context.library != nullptr, "the library loads");
		if (context.library) {
			try {
				read(context);
				write(context);
			} catch (const std::exception& e) {
				report(false, e.what());
			}
		}

		keepPollingDevice = false;
		context.device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
