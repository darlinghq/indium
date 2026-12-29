// Copyright (C) 2026 Lubos Dolezel
// Runs the same implicit-imageblock tile dispatch from AIR and mslc SPIR-V.
#include "tile.metallib.h"
#include "tile-mslc.spv.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {
	unsigned failures;
	unsigned beginPasses;
	unsigned endPasses;
	unsigned dispatches;
	unsigned imageCopies;
	thread_local bool forceCopy;
	thread_local bool disableStorageMultisample;
	thread_local bool disableStorageFormat;
	PFN_vkCmdBeginRenderPass originalBeginPass;
	PFN_vkCmdEndRenderPass originalEndPass;
	PFN_vkCmdDispatch originalDispatch;
	PFN_vkCmdCopyImage originalCopyImage;
	PFN_vkGetPhysicalDeviceFormatProperties originalFormatProperties;
	PFN_vkGetPhysicalDeviceFormatProperties2 originalFormatProperties2;
	PFN_vkGetPhysicalDeviceFeatures2 originalDeviceFeatures;

	VKAPI_ATTR void VKAPI_CALL countBeginPass(VkCommandBuffer commandBuffer, const VkRenderPassBeginInfo* info, VkSubpassContents contents) {
		++beginPasses;
		originalBeginPass(commandBuffer, info, contents);
	}
	VKAPI_ATTR void VKAPI_CALL countEndPass(VkCommandBuffer commandBuffer) {
		++endPasses;
		originalEndPass(commandBuffer);
	}
	VKAPI_ATTR void VKAPI_CALL countDispatch(VkCommandBuffer commandBuffer, uint32_t x, uint32_t y, uint32_t z) {
		++dispatches;
		originalDispatch(commandBuffer, x, y, z);
	}
	VKAPI_ATTR void VKAPI_CALL countCopyImage(VkCommandBuffer commandBuffer, VkImage source, VkImageLayout sourceLayout,
		VkImage destination, VkImageLayout destinationLayout, uint32_t count, const VkImageCopy* regions) {
		++imageCopies;
		originalCopyImage(commandBuffer, source, sourceLayout, destination, destinationLayout, count, regions);
	}
	VKAPI_ATTR void VKAPI_CALL tileFormatProperties(VkPhysicalDevice device, VkFormat format, VkFormatProperties* properties) {
		originalFormatProperties(device, format, properties);
		if (forceCopy) {
			properties->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
			properties->linearTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
		}
	}
	VKAPI_ATTR void VKAPI_CALL tileDeviceFeatures(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
		originalDeviceFeatures(device, features);
		if (disableStorageMultisample) features->features.shaderStorageImageMultisample = VK_FALSE;
	}
	VKAPI_ATTR void VKAPI_CALL tileFormatProperties2(VkPhysicalDevice device, VkFormat format, VkFormatProperties2* properties) {
		originalFormatProperties2(device, format, properties);
		if (!disableStorageFormat) return;
		for (auto* next = static_cast<VkBaseOutStructure*>(properties->pNext); next; next = next->pNext) {
			if (next->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
				auto* formats = reinterpret_cast<VkFormatProperties3*>(next);
				formats->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;
			}
		}
	}

	std::shared_ptr<Indium::Texture> formatTarget(Indium::Device& device, const Indium::TextureDescriptor& descriptor, bool useCopy) {
		struct Reset { ~Reset() { forceCopy = false; } } reset;
		forceCopy = useCopy;
		return device.newTexture(descriptor);
	}

	void report(bool ok, const char* what) {
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
		failures += !ok;
	}

	void reportBytes(const std::vector<uint8_t>& actual, const std::vector<uint8_t>& expected, const char* what) {
		const bool ok = actual == expected;
		report(ok, what);
		if (!ok) {
			std::printf("  got");
			for (auto byte: actual) std::printf(" %02x", byte);
			std::printf(", expected");
			for (auto byte: expected) std::printf(" %02x", byte);
			std::printf("\n");
		}
	}

	Indium::LibraryReflection mslcReflection() {
		Indium::FunctionReflection function;
		function.functionType = Indium::FunctionType::Kernel;
		function.implicitImageblock = true;
		function.textureFlags = Indium::FunctionReflection::TextureFlags { 0, 32, 0, 16 };
		Indium::BindingDescriptor binding;
		binding.type = Indium::BindingType::Texture;
		binding.index = 127;
		binding.internalIndex = 0;
		binding.textureAccessType = Indium::TextureAccessType::ReadWrite;
		function.bindings.push_back(binding);
		function.tileAttachments.push_back({ 0, 127, 0, 8, "half4", "color" });
		Indium::LibraryReflection result;
		result.functions.emplace("invertTile", std::move(function));
		Indium::FunctionReflection average;
		average.functionType = Indium::FunctionType::Kernel;
		average.implicitImageblock = true;
		average.textureFlags = Indium::FunctionReflection::TextureFlags { 0, 32, 0, 16 };
		average.threadgroupArguments.push_back({ 0, 3, 16 });
		Indium::BindingDescriptor output;
		output.type = Indium::BindingType::Buffer;
		output.index = 0;
		output.internalIndex = 0;
		average.bindings.push_back(output);
		Indium::BindingDescriptor count = output;
		count.index = 1;
		average.bindings.push_back(count);
		Indium::BindingDescriptor attachment = binding;
		attachment.internalIndex = 1;
		average.bindings.push_back(attachment);
		average.tileAttachments.push_back({ 0, 127, 0, 8, "half4", "color" });
		result.functions.emplace("averageTile", std::move(average));
		Indium::FunctionReflection light;
		light.functionType = Indium::FunctionType::Kernel;
		light.implicitImageblock = true;
		light.textureFlags = Indium::FunctionReflection::TextureFlags { 0, 32, 0, 16 };
		Indium::BindingDescriptor lightBuffer;
		lightBuffer.type = Indium::BindingType::Buffer;
		lightBuffer.index = 0;
		lightBuffer.internalIndex = 0;
		light.bindings.push_back(lightBuffer);
		Indium::BindingDescriptor ramp;
		ramp.type = Indium::BindingType::Texture;
		ramp.index = 0;
		ramp.internalIndex = 1;
		ramp.textureAccessType = Indium::TextureAccessType::Sample;
		light.bindings.push_back(ramp);
		const char* types[] = { "half4", "half4", "float", "uint4" };
		const char* names[] = { "lit", "albedo", "depth", "material" };
		const size_t offsets[] = { 0, 8, 16, 32 };
		const size_t sizes[] = { 8, 8, 4, 16 };
		for (size_t i = 0; i < 4; ++i) {
			Indium::BindingDescriptor image = binding;
			image.index = 127 - i;
			image.internalIndex = 2 + i;
			light.bindings.push_back(image);
			light.tileAttachments.push_back({ i, 127 - i, offsets[i], sizes[i], types[i], names[i] });
		}
		Indium::BindingDescriptor sampler;
		sampler.type = Indium::BindingType::Sampler;
		sampler.index = 0;
		sampler.internalIndex = 6;
		light.bindings.push_back(sampler);
		result.functions.emplace("lightTile", std::move(light));
		Indium::FunctionReflection fragment;
		fragment.functionType = Indium::FunctionType::Fragment;
		fragment.fragmentImageblock = true;
		result.functions.emplace("accumulateFragment", std::move(fragment));
		return result;
	}

	bool throwsContaining(const std::function<void()>& operation, const char* text) {
		try {
			operation();
		} catch (const std::exception& exception) {
			return std::string(exception.what()).find(text) != std::string::npos;
		}
		return false;
	}

	std::shared_ptr<Indium::RenderPipelineState> tilePipeline(Indium::Device& device,
		const std::shared_ptr<Indium::Function>& function, Indium::PixelFormat format = Indium::PixelFormat::RGBA8Unorm) {
		Indium::TileRenderPipelineDescriptor descriptor;
		descriptor.tileFunction = function;
		descriptor.colorAttachments = { format };
		descriptor.threadgroupSizeMatchesTileSize = true;
		return device.newTileRenderPipelineState(descriptor);
	}

	bool runCase(Indium::Device& device, Indium::CommandQueue& queue,
		const std::shared_ptr<Indium::RenderPipelineState>& tile, const std::shared_ptr<Indium::RenderPipelineState>& draw,
		size_t width, size_t height, size_t tileSize, bool twice) {
		auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, width, height, false);
		textureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto texture = device.newTexture(textureDescriptor);
		const float rect[] = { -1, -1, 1, 1 };
		// Green is 128/255 and not 0.5: 127.5 is halfway between two bytes, and drivers round it either way.
		const float color[] = { .25f, 128 / 255.0f, .75f, 1 };
		auto rectBuffer = device.newBuffer(rect, sizeof(rect), Indium::ResourceOptions::StorageModeShared);
		auto colorBuffer = device.newBuffer(color, sizeof(color), Indium::ResourceOptions::StorageModeShared);

		Indium::RenderPassDescriptor pass;
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = texture;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.tileWidth = tileSize;
		pass.tileHeight = tileSize;
		auto command = queue.commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(draw);
		encoder->setVertexBuffer(rectBuffer, 0, 0);
		encoder->setVertexBuffer(colorBuffer, 0, 1);
		encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		encoder->setRenderPipelineState(tile);
		encoder->dispatchThreadsPerTile({ tileSize, tileSize, 1 });
		if (twice) {
			encoder->dispatchThreadsPerTile({ tileSize, tileSize, 1 });
		} else {
			// Selecting the tile pipeline does not replace the pipeline used by draws.
			encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		}
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		std::vector<uint32_t> pixels(width * height);
		texture->getBytes(Indium::Region::make2D(0, 0, width, height), 0, pixels.data(), width * 4);
		const uint32_t expected = twice ? 0xffbf8040u : 0xffffffffu;
		for (auto pixel: pixels) {
			if (pixel != expected) return false;
		}
		return true;
	}

	bool runAverage(Indium::Device& device, Indium::CommandQueue& queue,
		const std::shared_ptr<Indium::RenderPipelineState>& tile, const std::shared_ptr<Indium::RenderPipelineState>& draw,
		size_t tileSize = 16) {
		constexpr size_t width = 70, height = 45;
		const uint32_t tilesPerRow = (width + tileSize - 1) / tileSize;
		const uint32_t tileRows = (height + tileSize - 1) / tileSize;
		auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, width, height, false);
		textureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto texture = device.newTexture(textureDescriptor);
		const float rect[] = { -1, -1, 1, 1 };
		const float color[] = { .25f, 128 / 255.0f, .75f, 1 };
		auto rectBuffer = device.newBuffer(rect, sizeof(rect), Indium::ResourceOptions::StorageModeShared);
		auto colorBuffer = device.newBuffer(color, sizeof(color), Indium::ResourceOptions::StorageModeShared);
		auto averages = device.newBuffer(tilesPerRow * tileRows * 4 * sizeof(float), Indium::ResourceOptions::StorageModeShared);
		auto tiles = device.newBuffer(&tilesPerRow, sizeof(tilesPerRow), Indium::ResourceOptions::StorageModeShared);
		Indium::RenderPassDescriptor pass;
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = texture;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.tileWidth = tileSize;
		pass.tileHeight = tileSize;
		auto command = queue.commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(draw);
		encoder->setVertexBuffer(rectBuffer, 0, 0);
		encoder->setVertexBuffer(colorBuffer, 0, 1);
		encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		encoder->setRenderPipelineState(tile);
		encoder->setTileBuffer(averages, 0, 0);
		encoder->setTileBuffer(tiles, 0, 1);
		encoder->setTileThreadgroupMemoryLength(tileSize * tileSize * 16, 0, 0);
		encoder->dispatchThreadsPerTile({ tileSize, tileSize, 1 });
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		std::vector<uint8_t> pixels(width * height * 4);
		texture->getBytes(Indium::Region::make2D(0, 0, width, height), 0, pixels.data(), width * 4);
		const float* sums = static_cast<const float*>(averages->contents());
		for (uint32_t ty = 0; ty < tileRows; ++ty) {
			for (uint32_t tx = 0; tx < tilesPerRow; ++tx) {
				const size_t covered = std::min<size_t>(tileSize, width - tx * tileSize)
					* std::min<size_t>(tileSize, height - ty * tileSize);
				const float scale = float(covered) / float(tileSize * tileSize);
				const float expected[4] = { (64.0f / 255.0f) * scale, (128.0f / 255.0f) * scale,
					(191.0f / 255.0f) * scale, scale };
				for (size_t c = 0; c < 4; ++c) {
					const float actual = sums[(ty * tilesPerRow + tx) * 4 + c];
					if (!std::isfinite(actual) || std::abs(actual - expected[c]) > .002f) return false;
				}
				for (size_t y = ty * tileSize; y < std::min(height, (ty + 1) * tileSize); ++y) {
					for (size_t x = tx * tileSize; x < std::min(width, (tx + 1) * tileSize); ++x) {
						for (size_t c = 0; c < 4; ++c) {
							if (std::abs(int(pixels[(y * width + x) * 4 + c]) - int(expected[c] * 255 + .5f)) > 1) return false;
						}
					}
				}
			}
		}
		return true;
	}

	size_t pixelBytes(Indium::PixelFormat format) {
		switch (format) {
			case Indium::PixelFormat::RGBA16Unorm:
			case Indium::PixelFormat::RGBA16Float: return 8;
			default: return 4;
		}
	}

	std::vector<uint8_t> runFormat(Indium::Device& device, Indium::CommandQueue& queue,
		Indium::Library& graphics, const std::shared_ptr<Indium::RenderPipelineState>& tile, Indium::PixelFormat format,
		bool copy = false, size_t threads = 4) {
		Indium::RenderPipelineDescriptor drawDescriptor;
		drawDescriptor.vertexFunction = graphics.newFunction("quadVertex");
		drawDescriptor.fragmentFunction = graphics.newFunction("plainFragment");
		drawDescriptor.colorAttachments.resize(1);
		drawDescriptor.colorAttachments[0].pixelFormat = format;
		auto draw = device.newRenderPipelineState(drawDescriptor);
		auto textureDescriptor = Indium::TextureDescriptor::texture2DDescriptor(format, 4, 4, false);
		textureDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto texture = formatTarget(device, textureDescriptor, copy);
		const float rect[] = { -1, -1, 1, 1 };
		const float color[] = { .25f, 128 / 255.0f, .75f, 1 };
		auto rectBuffer = device.newBuffer(rect, sizeof(rect), Indium::ResourceOptions::StorageModeShared);
		auto colorBuffer = device.newBuffer(color, sizeof(color), Indium::ResourceOptions::StorageModeShared);
		Indium::RenderPassDescriptor pass;
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = texture;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.tileWidth = 4;
		pass.tileHeight = 4;
		auto command = queue.commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(draw);
		encoder->setVertexBuffer(rectBuffer, 0, 0);
		encoder->setVertexBuffer(colorBuffer, 0, 1);
		encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		encoder->setRenderPipelineState(tile);
		encoder->dispatchThreadsPerTile({ threads, threads, 1 });
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		const size_t rowBytes = 4 * pixelBytes(format);
		std::vector<uint8_t> result(4 * rowBytes);
		texture->getBytes(Indium::Region::make2D(0, 0, 4, 4), 0, result.data(), rowBytes);
		return result;
	}

	std::vector<uint8_t> runLight(Indium::Device& device, Indium::CommandQueue& queue,
		Indium::Library& graphics, const std::shared_ptr<Indium::RenderPipelineState>& tile, bool copy = false) {
		const std::vector<Indium::PixelFormat> formats { Indium::PixelFormat::RGBA16Float,
			Indium::PixelFormat::RGBA8Unorm, Indium::PixelFormat::R32Float, Indium::PixelFormat::RGBA8Uint };
		Indium::RenderPipelineDescriptor drawDescriptor;
		drawDescriptor.vertexFunction = graphics.newFunction("quadVertex");
		drawDescriptor.fragmentFunction = graphics.newFunction("gbufferFragment");
		for (auto format: formats) {
			drawDescriptor.colorAttachments.push_back({});
			drawDescriptor.colorAttachments.back().pixelFormat = format;
		}
		auto draw = device.newRenderPipelineState(drawDescriptor);
		std::vector<std::shared_ptr<Indium::Texture>> targets;
		Indium::RenderPassDescriptor pass;
		for (auto format: formats) {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(format, 8, 8, false);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto target = formatTarget(device, descriptor, copy);
			targets.push_back(target);
			pass.colorAttachments.push_back({});
			pass.colorAttachments.back().texture = target;
			pass.colorAttachments.back().loadAction = Indium::LoadAction::Clear;
			pass.colorAttachments.back().storeAction = Indium::StoreAction::Store;
		}
		pass.tileWidth = 4;
		pass.tileHeight = 4;
		const float rect[] = { -1, -1, 1, 1 };
		const float color[] = { .25f, 128 / 255.0f, .75f, 1 };
		const float light[] = { .5f, .5f, .5f, 1 };
		auto rectBuffer = device.newBuffer(rect, sizeof(rect), Indium::ResourceOptions::StorageModeShared);
		auto colorBuffer = device.newBuffer(color, sizeof(color), Indium::ResourceOptions::StorageModeShared);
		auto lightBuffer = device.newBuffer(light, sizeof(light), Indium::ResourceOptions::StorageModeShared);
		auto rampDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 1, 1, false);
		rampDescriptor.usage = Indium::TextureUsage::ShaderRead;
		auto ramp = device.newTexture(rampDescriptor);
		const uint32_t white = 0xffffffffu;
		ramp->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, &white, 4);
		auto sampler = device.newSamplerState(Indium::SamplerDescriptor {});
		auto command = queue.commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(draw);
		encoder->setVertexBuffer(rectBuffer, 0, 0);
		encoder->setVertexBuffer(colorBuffer, 0, 1);
		encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		encoder->setRenderPipelineState(tile);
		encoder->setTileBuffer(lightBuffer, 0, 0);
		encoder->setTileTexture(ramp, 0);
		encoder->setTileSamplerState(sampler, 0);
		encoder->dispatchThreadsPerTile({ 4, 4, 1 });
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		std::vector<uint8_t> result;
		for (size_t i = 0; i < targets.size(); ++i) {
			const size_t rowBytes = 8 * pixelBytes(formats[i]);
			const size_t start = result.size();
			result.resize(start + 8 * rowBytes);
			targets[i]->getBytes(Indium::Region::make2D(0, 0, 8, 8), 0, result.data() + start, rowBytes);
		}
		return result;
	}

	bool runFirstDispatch(Indium::Device& device, Indium::CommandQueue& queue,
		const std::shared_ptr<Indium::RenderPipelineState>& tile, bool load) {
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 8, 8, false);
		descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto texture = device.newTexture(descriptor);
		const uint32_t initial = 0xffbf8040u;
		const std::vector<uint32_t> initialPixels(64, initial);
		if (load) texture->replaceRegion(Indium::Region::make2D(0, 0, 8, 8), 0, initialPixels.data(), 8 * 4);
		Indium::RenderPassDescriptor pass;
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = texture;
		pass.colorAttachments[0].loadAction = load ? Indium::LoadAction::Load : Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.tileWidth = 4;
		pass.tileHeight = 4;
		auto command = queue.commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(tile);
		encoder->dispatchThreadsPerTile({ 4, 4, 1 });
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		uint32_t result = 0;
		texture->getBytes(Indium::Region::make2D(0, 0, 1, 1), 0, &result, 4);
		return result == (load ? 0xff407fbfu : 0xffffffffu);
	}

	bool runMemoryless(Indium::Device& device, Indium::CommandQueue& queue,
		const std::shared_ptr<Indium::RenderPipelineState>& tile) {
		try {
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 8, 8, false);
			descriptor.resourceOptions = Indium::ResourceOptions::StorageModeMemoryless;
			descriptor.usage = Indium::TextureUsage::RenderTarget;
			auto texture = device.newTexture(descriptor);
			Indium::RenderPassDescriptor pass;
			pass.colorAttachments.resize(1);
			pass.colorAttachments[0].texture = texture;
			pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
			pass.colorAttachments[0].storeAction = Indium::StoreAction::DontCare;
			pass.tileWidth = 4;
			pass.tileHeight = 4;
			auto command = queue.commandBuffer();
			auto encoder = command->renderCommandEncoder(pass);
			encoder->setRenderPipelineState(tile);
			encoder->dispatchThreadsPerTile({ 4, 4, 1 });
			encoder->endEncoding();
			command->commit();
			command->waitUntilCompleted();
			return true;
		} catch (...) {
			return false;
		}
	}

	bool runDepthPreservation(Indium::Device& device, Indium::CommandQueue& queue, Indium::Library& graphics,
		const std::shared_ptr<Indium::RenderPipelineState>& tile) {
		Indium::RenderPipelineDescriptor pipelineDescriptor;
		pipelineDescriptor.vertexFunction = graphics.newFunction("quadVertex");
		pipelineDescriptor.fragmentFunction = graphics.newFunction("plainFragment");
		pipelineDescriptor.colorAttachments.resize(1);
		pipelineDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
		pipelineDescriptor.depthAttachmentPixelFormat = Indium::PixelFormat::Depth32Float;
		auto pipeline = device.newRenderPipelineState(pipelineDescriptor);
		auto colorDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 8, 8, false);
		colorDescriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
		auto colorTarget = device.newTexture(colorDescriptor);
		auto depthDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 8, 8, false);
		depthDescriptor.usage = Indium::TextureUsage::RenderTarget;
		auto depthTarget = device.newTexture(depthDescriptor);
		Indium::RenderPassDescriptor pass;
		pass.colorAttachments.resize(1);
		pass.colorAttachments[0].texture = colorTarget;
		pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
		pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
		pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
		pass.depthAttachment->texture = depthTarget;
		pass.depthAttachment->loadAction = Indium::LoadAction::Clear;
		pass.depthAttachment->storeAction = Indium::StoreAction::Store;
		pass.depthAttachment->clearDepth = 1;
		pass.tileWidth = 4;
		pass.tileHeight = 4;
		Indium::DepthStencilDescriptor depthStateDescriptor;
		depthStateDescriptor.depthCompareFunction = Indium::CompareFunction::Less;
		depthStateDescriptor.depthWriteEnabled = true;
		auto depthState = device.newDepthStencilState(depthStateDescriptor);
		const float rect[] = { -1, -1, 1, 1 };
		const float first[] = { .25f, 128 / 255.0f, .75f, 1 };
		const float second[] = { 0, 1, 0, 1 };
		auto rectBuffer = device.newBuffer(rect, sizeof(rect), Indium::ResourceOptions::StorageModeShared);
		auto firstBuffer = device.newBuffer(first, sizeof(first), Indium::ResourceOptions::StorageModeShared);
		auto secondBuffer = device.newBuffer(second, sizeof(second), Indium::ResourceOptions::StorageModeShared);
		auto command = queue.commandBuffer();
		auto encoder = command->renderCommandEncoder(pass);
		encoder->setRenderPipelineState(pipeline);
		encoder->setDepthStencilState(depthState);
		encoder->setVertexBuffer(rectBuffer, 0, 0);
		encoder->setVertexBuffer(firstBuffer, 0, 1);
		encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		encoder->setRenderPipelineState(tile);
		encoder->dispatchThreadsPerTile({ 4, 4, 1 });
		encoder->setVertexBuffer(secondBuffer, 0, 1);
		encoder->drawPrimitives(Indium::PrimitiveType::TriangleStrip, 0, 4);
		encoder->endEncoding();
		command->commit();
		command->waitUntilCompleted();
		uint32_t pixel = 0;
		colorTarget->getBytes(Indium::Region::make2D(0, 0, 1, 1), 0, &pixel, 4);
		return pixel == 0xff407fbfu;
	}
}

int main() {
	Indium::init(nullptr, 0, false);
	if (Indium::copyAllDevices().empty()) {
		std::printf("SKIP no device\n");
		Indium::finit();
		return 0;
	}
	{
		auto device = Indium::createSystemDefaultDevice();
		if (!Indium::DynamicVK::vkCmdBeginRenderPass.resolve() || !Indium::DynamicVK::vkCmdEndRenderPass.resolve()
			|| !Indium::DynamicVK::vkCmdDispatch.resolve() || !Indium::DynamicVK::vkCmdCopyImage.resolve()
			|| !Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties.resolve()
			|| !Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties2.resolve()
			|| !Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.resolve()) return 3;
		originalBeginPass = reinterpret_cast<PFN_vkCmdBeginRenderPass>(Indium::DynamicVK::vkCmdBeginRenderPass.pointer);
		originalEndPass = reinterpret_cast<PFN_vkCmdEndRenderPass>(Indium::DynamicVK::vkCmdEndRenderPass.pointer);
		originalDispatch = reinterpret_cast<PFN_vkCmdDispatch>(Indium::DynamicVK::vkCmdDispatch.pointer);
		originalCopyImage = reinterpret_cast<PFN_vkCmdCopyImage>(Indium::DynamicVK::vkCmdCopyImage.pointer);
		originalFormatProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties.pointer);
		originalFormatProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties2>(Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties2.pointer);
		originalDeviceFeatures = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.pointer);
		Indium::DynamicVK::vkCmdBeginRenderPass.pointer = reinterpret_cast<void*>(countBeginPass);
		Indium::DynamicVK::vkCmdEndRenderPass.pointer = reinterpret_cast<void*>(countEndPass);
		Indium::DynamicVK::vkCmdDispatch.pointer = reinterpret_cast<void*>(countDispatch);
		Indium::DynamicVK::vkCmdCopyImage.pointer = reinterpret_cast<void*>(countCopyImage);
		Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties.pointer = reinterpret_cast<void*>(tileFormatProperties);
		Indium::DynamicVK::vkGetPhysicalDeviceFormatProperties2.pointer = reinterpret_cast<void*>(tileFormatProperties2);
		Indium::DynamicVK::vkGetPhysicalDeviceFeatures2.pointer = reinterpret_cast<void*>(tileDeviceFeatures);
		std::atomic<bool> polling { true };
		std::thread poller([&]() { while (polling) device->pollEvents(100000000); });
		auto queue = device->newCommandQueue();
		auto air = device->newLibrary(tile_metallib, tile_metallib_len);
		std::string error;
		auto reflection = mslcReflection();
		auto source = device->newLibrary(tile_mslc_spv, tile_mslc_spv_len, reflection, &error);
		report(air != nullptr, "AIR tile library loads");
		report(source != nullptr, "mslc tile library loads");
		try {
			Indium::RenderPipelineDescriptor drawDescriptor;
			drawDescriptor.vertexFunction = air->newFunction("quadVertex");
			drawDescriptor.fragmentFunction = air->newFunction("plainFragment");
			drawDescriptor.colorAttachments.resize(1);
			drawDescriptor.colorAttachments[0].pixelFormat = Indium::PixelFormat::RGBA8Unorm;
			drawDescriptor.colorAttachments[0].blendingEnabled = true;
			drawDescriptor.colorAttachments[0].sourceRGBBlendFactor = Indium::BlendFactor::One;
			drawDescriptor.colorAttachments[0].destinationRGBBlendFactor = Indium::BlendFactor::One;
			drawDescriptor.colorAttachments[0].sourceAlphaBlendFactor = Indium::BlendFactor::One;
			drawDescriptor.colorAttachments[0].destinationAlphaBlendFactor = Indium::BlendFactor::One;
			auto draw = device->newRenderPipelineState(drawDescriptor);
			auto airTile = tilePipeline(*device, air->newFunction("invertTile"));
			auto sourceTile = tilePipeline(*device, source->newFunction("invertTile"));
			auto airAverage = tilePipeline(*device, air->newFunction("averageTile"));
			auto sourceAverage = tilePipeline(*device, source->newFunction("averageTile"));
			Indium::TileRenderPipelineDescriptor lightDescriptor;
			lightDescriptor.colorAttachments = { Indium::PixelFormat::RGBA16Float, Indium::PixelFormat::RGBA8Unorm,
				Indium::PixelFormat::R32Float, Indium::PixelFormat::RGBA8Uint };
			lightDescriptor.tileFunction = air->newFunction("lightTile");
			auto airLight = device->newTileRenderPipelineState(lightDescriptor);
			lightDescriptor.tileFunction = source->newFunction("lightTile");
			auto sourceLight = device->newTileRenderPipelineState(lightDescriptor);
			report(airTile->tileImageblockSampleLength() == sourceTile->tileImageblockSampleLength(), "AIR and mslc reflection match");
			report(runCase(*device, *queue, airTile, draw, 64, 32, 16, false), "AIR tile dispatch, draw before and after");
			report(runCase(*device, *queue, sourceTile, draw, 70, 45, 32, false), "mslc tile dispatch with border tiles");
			report(runCase(*device, *queue, airTile, draw, 70, 45, 16, true), "two tile dispatches in one pass");
			report(runFirstDispatch(*device, *queue, airTile, false), "tile dispatch is the first command after clear");
			report(runFirstDispatch(*device, *queue, sourceTile, true), "tile dispatch is the first command after load");
			Indium::TileRenderPipelineDescriptor flexibleTile;
			flexibleTile.tileFunction = air->newFunction("invertTile");
			flexibleTile.colorAttachments = { Indium::PixelFormat::RGBA8Unorm };
			auto mismatchTexture = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 8, 8, false);
			mismatchTexture.usage = Indium::TextureUsage::RenderTarget;
			Indium::RenderPassDescriptor mismatchPass;
			mismatchPass.colorAttachments.resize(1);
			mismatchPass.colorAttachments[0].texture = device->newTexture(mismatchTexture);
			mismatchPass.tileWidth = 4;
			mismatchPass.tileHeight = 4;
			auto mismatchCommand = queue->commandBuffer();
			auto mismatchEncoder = mismatchCommand->renderCommandEncoder(mismatchPass);
			mismatchEncoder->setRenderPipelineState(device->newTileRenderPipelineState(flexibleTile));
			report(throwsContaining([&]() { mismatchEncoder->dispatchThreadsPerTile({ 2, 4, 1 }); },
				"Implicit imageblocks require matching dispatch and tile dimensions along axes with multiple tiles"),
				"implicit tile dispatch refuses a different workgroup size along a tiled axis");
			mismatchEncoder->endEncoding();
			mismatchCommand->commit();
			mismatchCommand->waitUntilCompleted();
			report(runMemoryless(*device, *queue, airTile), "memoryless tile attachment survives the pass split");
			report(runDepthPreservation(*device, *queue, *air, airTile), "depth test state and contents survive the tile dispatch");
			report(runAverage(*device, *queue, airAverage, draw), "AIR tile average and output buffer");
			report(runAverage(*device, *queue, airAverage, draw, 32), "AIR tile average with 32x32 tiles and phi successors");
			report(runAverage(*device, *queue, sourceAverage, draw), "mslc tile average and output buffer");
			auto airLit = runLight(*device, *queue, *air, airLight);
			auto sourceLit = runLight(*device, *queue, *air, sourceLight);
			reportBytes(airLit, sourceLit, "AIR and mslc four-attachment lighting match");
			disableStorageMultisample = true;
			for (size_t sampleCount: { 2u, 4u }) {
				report(throwsContaining([&]() {
					Indium::TileRenderPipelineDescriptor multisample;
					multisample.tileFunction = air->newFunction("resolveSamples");
					multisample.colorAttachments = { Indium::PixelFormat::RGBA8Unorm };
					multisample.rasterSampleCount = sampleCount;
					device->newTileRenderPipelineState(multisample);
				}, "shaderStorageImageMultisample"), "missing multisampled storage-image feature is named");
			}
			disableStorageMultisample = false;
			disableStorageFormat = true;
			report(throwsContaining([&]() { tilePipeline(*device, air->newFunction("invertTile")); },
				"VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT"), "an unstorable tile format fails pipeline creation with the feature name");
			disableStorageFormat = false;

			auto layeredDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 4, 4, false);
			layeredDescriptor.textureType = Indium::TextureType::e2DArray;
			layeredDescriptor.arrayLength = 2;
			layeredDescriptor.usage = Indium::TextureUsage::RenderTarget;
			Indium::RenderPassDescriptor layeredPass;
			layeredPass.colorAttachments.resize(1);
			layeredPass.colorAttachments[0].texture = device->newTexture(layeredDescriptor);
			layeredPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
			layeredPass.renderTargetArrayLength = 2;
			auto layeredCommand = queue->commandBuffer();
			auto layeredEncoder = layeredCommand->renderCommandEncoder(layeredPass);
			layeredEncoder->setRenderPipelineState(airTile);
			const unsigned layeredBefore = dispatches;
			report(throwsContaining([&]() { layeredEncoder->dispatchThreadsPerTile({ 4, 4, 1 }); },
				"Layered tile render passes are not covered by the Metal tile-function documentation") && dispatches == layeredBefore,
				"layered tile pass raises the named error before dispatch");
			layeredEncoder->endEncoding();
			layeredCommand->commit();
			layeredCommand->waitUntilCompleted();

			const std::vector<Indium::PixelFormat> formats {
				Indium::PixelFormat::RGBA8Unorm, Indium::PixelFormat::BGRA8Unorm,
				Indium::PixelFormat::RGBA8Unorm_sRGB, Indium::PixelFormat::BGRA8Unorm_sRGB,
				Indium::PixelFormat::RGBA16Float, Indium::PixelFormat::RGB10A2Unorm,
				Indium::PixelFormat::RG11B10Float, Indium::PixelFormat::R32Float,
				Indium::PixelFormat::RGBA8Snorm, Indium::PixelFormat::RGBA16Unorm,
			};
			for (auto format: formats) {
				auto airFormat = tilePipeline(*device, air->newFunction("invertTile"), format);
				auto sourceFormat = tilePipeline(*device, source->newFunction("invertTile"), format);
				auto airBytes = runFormat(*device, *queue, *air, airFormat, format);
				auto sourceBytes = runFormat(*device, *queue, *air, sourceFormat, format);
				reportBytes(airBytes, sourceBytes, "AIR and mslc format conversion match");
				const std::vector<uint8_t> firstPixel(airBytes.begin(), airBytes.begin() + pixelBytes(format));
				if (format == Indium::PixelFormat::RGBA8Unorm) {
					reportBytes(firstPixel, { 191, 127, 64, 255 }, "RGBA8Unorm rounds as a render target");
				} else if (format == Indium::PixelFormat::BGRA8Unorm) {
					reportBytes(firstPixel, { 64, 127, 191, 255 }, "BGRA8Unorm rounds as a render target");
				} else if (format == Indium::PixelFormat::RGBA8Unorm_sRGB) {
					reportBytes(firstPixel, { 225, 187, 136, 255 }, "RGBA8 sRGB decodes and encodes once");
				} else if (format == Indium::PixelFormat::BGRA8Unorm_sRGB) {
					reportBytes(firstPixel, { 136, 187, 225, 255 }, "BGRA8 sRGB decodes and encodes once");
				} else if (format == Indium::PixelFormat::RGBA16Float) {
					uint16_t values[4];
					std::memcpy(values, firstPixel.data(), sizeof(values));
					report(values[0] == 0x3a00 && values[1] == 0x37f8 && values[2] == 0x3400 && values[3] == 0x3c00,
						"RGBA16Float rounds as a render target");
				} else if (format == Indium::PixelFormat::R32Float) {
					float value;
					std::memcpy(&value, airBytes.data(), sizeof(value));
					report(value == .75f, "R32Float keeps the red component");
				}
				const unsigned before = imageCopies;
				reportBytes(runFormat(*device, *queue, *air, airFormat, format, true), airBytes, "AIR scratch attachment preserves native bytes");
				reportBytes(runFormat(*device, *queue, *air, sourceFormat, format, true), sourceBytes, "mslc scratch attachment preserves native bytes");
				report(imageCopies - before == 4, "each scratch attachment receives an incoming and outgoing copy");
			}
			reportBytes(runLight(*device, *queue, *air, airLight, true), airLit, "AIR scratch attachments preserve lighting and integer bytes");
			reportBytes(runLight(*device, *queue, *air, sourceLight, true), sourceLit, "mslc scratch attachments preserve lighting and integer bytes");

			Indium::TileRenderPipelineDescriptor onePixel;
			onePixel.tileFunction = air->newFunction("invertTile");
			onePixel.colorAttachments = { Indium::PixelFormat::RGBA8Unorm };
			auto onePixelPipeline = device->newTileRenderPipelineState(onePixel);
			std::vector<uint8_t> expected = { 191, 127, 64, 255 };
			for (size_t i = 1; i < 16; ++i) expected.insert(expected.end(), { 64, 128, 191, 255 });
			reportBytes(runFormat(*device, *queue, *air, onePixelPipeline, Indium::PixelFormat::RGBA8Unorm, true, 1), expected,
				"scratch copy preserves pixels the tile shader leaves untouched");

			Indium::TileRenderPipelineDescriptor missing;
			report(throwsContaining([&]() { device->newTileRenderPipelineState(missing); }, "requires a tile function"), "missing function error");
			report(throwsContaining([&]() { tilePipeline(*device, air->newFunction("plainFragment")); }, "not an implicit-imageblock kernel"), "non-kernel error");
			report(throwsContaining([&]() { tilePipeline(*device, air->newFunction("lightTile")); }, "not present"), "missing attachment error");
			report(throwsContaining([&]() { tilePipeline(*device, air->newFunction("lightTile"), Indium::PixelFormat::RGBA8Uint); }, "does not fit"), "attachment format error");
			report(throwsContaining([&]() { tilePipeline(*device, air->newFunction("accumulateFragment")); }, "ordered fragment imageblock access"), "fragment imageblock error");
			for (const auto& library: { air, source }) {
				auto ordered = drawDescriptor;
				ordered.fragmentFunction = library->newFunction("accumulateFragment");
				report(ordered.fragmentFunction && throwsContaining([&]() { device->newRenderPipelineState(ordered); },
					"ordered fragment imageblock access"), "graphics pipeline refuses fragment imageblock access");
			}
			report(throwsContaining([&]() {
				Indium::TileRenderPipelineDescriptor multisample;
				multisample.tileFunction = air->newFunction("resolveSamples");
				multisample.colorAttachments = { Indium::PixelFormat::RGBA8Unorm };
				multisample.rasterSampleCount = 4;
				device->newTileRenderPipelineState(multisample);
			}, "Per-sample"), "multisample named error");

			const unsigned beginBefore = beginPasses, endBefore = endPasses, dispatchBefore = dispatches;
			auto plainDescriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, 4, 4, false);
			plainDescriptor.usage = Indium::TextureUsage::RenderTarget;
			auto plainTexture = device->newTexture(plainDescriptor);
			Indium::RenderPassDescriptor plainPass;
			plainPass.colorAttachments.resize(1);
			plainPass.colorAttachments[0].texture = plainTexture;
			plainPass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
			auto plainCommand = queue->commandBuffer();
			plainCommand->renderCommandEncoder(plainPass)->endEncoding();
			plainCommand->commit();
			plainCommand->waitUntilCompleted();
			report(beginPasses - beginBefore == 1 && endPasses - endBefore == 1 && dispatches == dispatchBefore,
				"a pass without a tile dispatch records one begin, one end and no compute dispatch");
		} catch (const std::exception& exception) {
			std::printf("FAIL exception: %s\n", exception.what());
			++failures;
		}
		polling = false;
		device->wakeupEventLoop();
		poller.join();
	}
	Indium::finit();
	return failures ? 1 : 0;
}
