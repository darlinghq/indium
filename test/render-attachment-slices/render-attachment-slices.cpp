// Copyright (C) 2026 Darling Developers
//
// A render pass attachment is one level of one slice of its texture (colorAttachments[n].level and .slice). This
// clears one face of a cube texture, one level of a mipmapped 2D texture and one slice of a 2D array texture through
// a color attachment and checks that only that subresource changed: the framebuffer used to take the image view of the
// whole texture, so the clear went to the first layer, or to level 0. With renderTargetArrayLength set the pass renders
// to that many layers, from the attachment's slice on, of the attachment's level: the same for a mipmapped texture or a
// slice above 0, which used to get the view of a single layer. The textures start out all zero.
// Depth and stencil are one attachment to Vulkan, so a pass whose depth and stencil attachments name different levels
// or slices of a texture renders both to the depth attachment's, and says so once; two textures are refused.
// Prints SKIP and exits 0 without a Vulkan device.

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

constexpr size_t side = 8;

// what the views and framebuffers made while a pass is begun look like
struct ViewSeen {
	VkImageViewType type;
	uint32_t base, count;
	uint32_t level;
	VkImageView view;
};
std::vector<ViewSeen> viewsSeen;
std::vector<uint32_t> framebufferLayers;
std::vector<std::vector<VkImageView>> framebufferAttachments;
PFN_vkCreateImageView originalCreateImageView;
PFN_vkCreateFramebuffer originalCreateFramebuffer;

VkResult VKAPI_CALL recordImageView(VkDevice device, const VkImageViewCreateInfo* info, const VkAllocationCallbacks* allocator, VkImageView* view) {
	auto result = originalCreateImageView(device, info, allocator, view);
	viewsSeen.push_back({ info->viewType, info->subresourceRange.baseArrayLayer, info->subresourceRange.layerCount, info->subresourceRange.baseMipLevel, *view });
	return result;
}

VkResult VKAPI_CALL recordFramebuffer(VkDevice device, const VkFramebufferCreateInfo* info, const VkAllocationCallbacks* allocator, VkFramebuffer* framebuffer) {
	framebufferLayers.push_back(info->layers);
	framebufferAttachments.emplace_back(info->pAttachments, info->pAttachments + info->attachmentCount);
	return originalCreateFramebuffer(device, info, allocator, framebuffer);
}

// the red byte that clearing to `index` writes: each subresource gets its own value, 32, 64, ...
uint8_t redFor(size_t index) {
	return static_cast<uint8_t>((index + 1) * 32);
}

}

int main() {
	Indium::init(nullptr, 0, false);

	{
		auto all = Indium::copyAllDevices();
		if (all.empty()) {
			std::printf("SKIP no device\n");
			Indium::finit();
			return 0;
		}

		auto device = Indium::createSystemDefaultDevice();
		if (!Indium::DynamicVK::vkCreateImageView.resolve() || !Indium::DynamicVK::vkCreateFramebuffer.resolve()) {
			return 3;
		}
		originalCreateImageView = reinterpret_cast<PFN_vkCreateImageView>(Indium::DynamicVK::vkCreateImageView.pointer);
		Indium::DynamicVK::vkCreateImageView.pointer = reinterpret_cast<void*>(recordImageView);
		originalCreateFramebuffer = reinterpret_cast<PFN_vkCreateFramebuffer>(Indium::DynamicVK::vkCreateFramebuffer.pointer);
		Indium::DynamicVK::vkCreateFramebuffer.pointer = reinterpret_cast<void*>(recordFramebuffer);
		bool keepPollingDevice = true;
		std::thread devicePollingThread([&]() {
			while (keepPollingDevice) {
				device->pollEvents(UINT64_MAX);
			}
		});
		auto queue = device->newCommandQueue();

		// fills every level and slice of `texture` with zero
		auto zero = [&](const std::shared_ptr<Indium::Texture>& texture, size_t levels, size_t slices) {
			for (size_t level = 0; level < levels; ++level) {
				size_t extent = std::max<size_t>(side >> level, 1);
				std::vector<uint8_t> zeros(extent * extent * 4, 0);
				for (size_t slice = 0; slice < slices; ++slice) {
					texture->replaceRegion(Indium::Region::make2D(0, 0, extent, extent), level, slice, zeros.data(), extent * 4, extent * extent * 4);
				}
			}
		};

		// clears level `level`, slice `slice` of `texture` to red = redFor(index) through a color attachment
		auto clear = [&](const std::shared_ptr<Indium::Texture>& texture, size_t level, size_t slice, size_t index, size_t layers = 0) {
			Indium::RenderPassDescriptor pass {};
			pass.renderTargetArrayLength = layers;
			pass.colorAttachments.resize(1);
			pass.colorAttachments[0].texture = texture;
			pass.colorAttachments[0].level = level;
			pass.colorAttachments[0].slice = slice;
			pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
			pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
			pass.colorAttachments[0].clearColor = Indium::ClearColor(redFor(index) / 255.0, 0, 0, 1);
			auto commandBuffer = queue->commandBuffer();
			auto encoder = commandBuffer->renderCommandEncoder(pass);
			encoder->endEncoding();
			commandBuffer->commit();
			commandBuffer->waitUntilCompleted();
		};

		// the red byte of the middle texel of one level and slice
		auto red = [&](const std::shared_ptr<Indium::Texture>& texture, size_t level, size_t slice) {
			size_t extent = std::max<size_t>(side >> level, 1);
			std::vector<uint8_t> texels(extent * extent * 4, 0xEE);
			texture->getBytes(Indium::Region::make2D(0, 0, extent, extent), level, slice, texels.data(), extent * 4, extent * extent * 4);
			return texels[((extent / 2) * extent + extent / 2) * 4];
		};

		// each face of a cube
		{
			auto descriptor = Indium::TextureDescriptor::textureCubeDescriptor(Indium::PixelFormat::RGBA8Unorm, side, false);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto cube = device->newTexture(descriptor);
			zero(cube, 1, 6);
			clear(cube, 0, 3, 3);
			bool onlyFaceThree = true;
			for (size_t face = 0; face < 6; ++face) {
				onlyFaceThree = onlyFaceThree && red(cube, 0, face) == (face == 3 ? redFor(3) : 0);
			}
			report(onlyFaceThree, "clearing face 3 of a cube changes face 3 and no other face");
			clear(cube, 0, 5, 5);
			report(red(cube, 0, 5) == redFor(5) && red(cube, 0, 3) == redFor(3) && red(cube, 0, 0) == 0, "clearing face 5 changes face 5 only");
		}

		// a level above 0 of a mipmapped 2D texture
		{
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, true);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto texture = device->newTexture(descriptor);
			zero(texture, descriptor.mipmapLevelCount, 1);
			clear(texture, 2, 0, 1);
			report(red(texture, 2, 0) == redFor(1) && red(texture, 0, 0) == 0 && red(texture, 1, 0) == 0 && red(texture, 3, 0) == 0,
				"clearing level 2 of a mipmapped texture changes level 2 and no other level");
		}

		// a slice of a 2D array texture
		{
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
			descriptor.textureType = Indium::TextureType::e2DArray;
			descriptor.arrayLength = 4;
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto array = device->newTexture(descriptor);
			zero(array, 1, 4);
			clear(array, 0, 2, 2);
			bool onlySliceTwo = true;
			for (size_t slice = 0; slice < 4; ++slice) {
				onlySliceTwo = onlySliceTwo && red(array, 0, slice) == (slice == 2 ? redFor(2) : 0);
			}
			report(onlySliceTwo, "clearing slice 2 of a 2D array changes slice 2 and no other slice");
		}

		// a pass that renders to several layers: those of the attachment's level from its slice on, and no others
		{
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, true);
			descriptor.textureType = Indium::TextureType::e2DArray;
			descriptor.arrayLength = 4;
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto array = device->newTexture(descriptor);
			zero(array, descriptor.mipmapLevelCount, 4);
			clear(array, 1, 1, 1, 2);
			bool ok = true;
			for (size_t level = 0; level < descriptor.mipmapLevelCount; ++level) {
				for (size_t slice = 0; slice < 4; ++slice) {
					ok = ok && red(array, level, slice) == (level == 1 && (slice == 1 || slice == 2) ? redFor(1) : 0);
				}
			}
			report(ok, "rendering 2 layers from slice 1 of level 1 of a mipmapped array changes those layers of that level only");

			zero(array, descriptor.mipmapLevelCount, 4);
			clear(array, 0, 0, 2, 4);
			ok = true;
			for (size_t slice = 0; slice < 4; ++slice) {
				ok = ok && red(array, 0, slice) == redFor(2) && red(array, 1, slice) == 0;
			}
			report(ok, "rendering 4 layers of level 0 of a mipmapped array changes all four layers and no other level");
		}
		{
			// fewer layers than the texture has, from its first
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
			descriptor.textureType = Indium::TextureType::e2DArray;
			descriptor.arrayLength = 4;
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto array = device->newTexture(descriptor);
			zero(array, 1, 4);
			clear(array, 0, 0, 3, 2);
			report(red(array, 0, 0) == redFor(3) && red(array, 0, 1) == redFor(3) && red(array, 0, 2) == 0 && red(array, 0, 3) == 0,
				"rendering 2 layers of a 4 layer array changes its first two layers");
		}
		{
			auto descriptor = Indium::TextureDescriptor::textureCubeDescriptor(Indium::PixelFormat::RGBA8Unorm, side, true);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto cube = device->newTexture(descriptor);
			zero(cube, descriptor.mipmapLevelCount, 6);
			clear(cube, 1, 0, 3, 6);
			bool ok = true;
			for (size_t level = 0; level < descriptor.mipmapLevelCount; ++level) {
				for (size_t face = 0; face < 6; ++face) {
					ok = ok && red(cube, level, face) == (level == 1 ? redFor(3) : 0);
				}
			}
			report(ok, "rendering all 6 faces of level 1 of a mipmapped cube changes every face of that level only");
		}

		// a multisample array has no texels to read back from the host, so look at what the pass was given: a framebuffer of
		// 2 layers over a view of layers 1 and 2
		{
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
			descriptor.textureType = Indium::TextureType::e2DMultisampleArray;
			descriptor.sampleCount = 4;
			descriptor.arrayLength = 4;
			descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
			descriptor.usage = Indium::TextureUsage::RenderTarget;
			auto multisample = device->newTexture(descriptor);
			if (!multisample) {
				std::printf("SKIP no multisample array textures\n");
			} else {
				Indium::RenderPassDescriptor pass {};
				pass.renderTargetArrayLength = 2;
				pass.colorAttachments.resize(1);
				pass.colorAttachments[0].texture = multisample;
				pass.colorAttachments[0].slice = 1;
				pass.colorAttachments[0].loadAction = Indium::LoadAction::Clear;
				pass.colorAttachments[0].storeAction = Indium::StoreAction::Store;
				viewsSeen.clear();
				framebufferLayers.clear();
				auto commandBuffer = queue->commandBuffer();
				auto encoder = commandBuffer->renderCommandEncoder(pass);
				encoder->endEncoding();
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				bool view = false;
				for (const auto& seen: viewsSeen) {
					view = view || (seen.type == VK_IMAGE_VIEW_TYPE_2D_ARRAY && seen.base == 1 && seen.count == 2);
				}
				report(view && framebufferLayers.size() == 1 && framebufferLayers[0] == 2,
					"rendering 2 layers from slice 1 of a multisample array attaches an array view of those layers");
			}
		}

		// depth and stencil of one texture: both are rendered to the level and slice the depth attachment names, and a
		// pass whose stencil attachment names another one says so, once
		{
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float_Stencil8, side, side, true);
			descriptor.textureType = Indium::TextureType::e2DArray;
			descriptor.arrayLength = 4;
			descriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
			descriptor.usage = Indium::TextureUsage::RenderTarget;
			std::shared_ptr<Indium::Texture> depthStencil, other;
			try {
				depthStencil = device->newTexture(descriptor);
				other = device->newTexture(descriptor);
			} catch (const std::runtime_error&) {
			}
			if (!depthStencil || !other) {
				std::printf("SKIP no combined depth and stencil array textures\n");
			} else {
				// begins a pass with these attachments and says whether its framebuffer has one attachment, the view of
				// level `level` and slice `slice`; `what` is the error if it cannot be begun
				auto rendersTo = [&](const std::shared_ptr<Indium::Texture>& stencil, size_t depthLevel, size_t depthSlice, size_t stencilLevel, size_t stencilSlice, size_t level, size_t slice, std::string& what) {
					Indium::RenderPassDescriptor pass {};
					pass.depthAttachment = Indium::RenderPassDepthAttachmentDescriptor {};
					pass.depthAttachment->texture = depthStencil;
					pass.depthAttachment->level = depthLevel;
					pass.depthAttachment->slice = depthSlice;
					pass.stencilAttachment = Indium::RenderPassStencilAttachmentDescriptor {};
					pass.stencilAttachment->texture = stencil;
					pass.stencilAttachment->level = stencilLevel;
					pass.stencilAttachment->slice = stencilSlice;
					viewsSeen.clear();
					framebufferAttachments.clear();
					auto commandBuffer = queue->commandBuffer();
					try {
						auto encoder = commandBuffer->renderCommandEncoder(pass);
						encoder->endEncoding();
					} catch (const std::runtime_error& e) {
						what = e.what();
						return false;
					}
					commandBuffer->commit();
					commandBuffer->waitUntilCompleted();
					if (framebufferAttachments.size() != 1 || framebufferAttachments[0].size() != 1) {
						return false;
					}
					for (const auto& seen: viewsSeen) {
						if (seen.view == framebufferAttachments[0][0]) {
							return seen.type == VK_IMAGE_VIEW_TYPE_2D && seen.level == level && seen.base == slice && seen.count == 1;
						}
					}
					return false;
				};

				// what the passes write to stderr
				std::fflush(stderr);
				int savedStderr = dup(STDERR_FILENO);
				std::FILE* captured = std::tmpfile();
				dup2(fileno(captured), STDERR_FILENO);

				std::string what;
				bool same = rendersTo(depthStencil, 1, 2, 1, 2, 1, 2, what);
				bool slices = rendersTo(depthStencil, 0, 1, 0, 2, 0, 1, what);
				bool levels = rendersTo(depthStencil, 0, 1, 1, 1, 0, 1, what);
				// what an application does that sets the slice of the depth attachment only
				bool depthOnly = rendersTo(depthStencil, 0, 3, 0, 0, 0, 3, what);
				bool first = rendersTo(depthStencil, 0, 0, 0, 3, 0, 0, what);
				bool separate = rendersTo(other, 0, 1, 0, 1, 0, 1, what);

				std::fflush(stderr);
				dup2(savedStderr, STDERR_FILENO);
				close(savedStderr);
				std::string log(static_cast<size_t>(std::ftell(captured)), 0);
				std::rewind(captured);
				log.resize(std::fread(log.data(), 1, log.size(), captured));
				std::fclose(captured);
				size_t warnings = 0;
				const std::string warning = "both are rendered to the depth attachment's";
				for (size_t at = log.find(warning); at != std::string::npos; at = log.find(warning, at + 1)) {
					++warnings;
				}

				report(same, "depth and stencil of the same level and slice render to a view of that slice");
				report(slices, "with a stencil attachment of another slice, the pass renders to the depth attachment's slice");
				report(levels, "with one of another level, to the depth attachment's level");
				report(depthOnly, "with the slice set on the depth attachment only, to that slice");
				report(first, "with the slice set on the stencil attachment only, to slice 0");
				report(warnings == 1 && log.find("level 0, slice 1 and its stencil attachment at level 0, slice 2") != std::string::npos,
					"the four passes that differ are warned about once, with the levels and slices of the first");
				report(!separate && what.find("Separate depth and stencil textures") != std::string::npos, "depth and stencil of two textures are refused");
				what.clear();
				bool beyond = rendersTo(depthStencil, 0, 4, 0, 4, 0, 4, what);
				report(!beyond && what.find("The depth attachment of a render pass names level 0, slice 4") != std::string::npos,
					"a depth attachment of a slice the texture does not have is refused by name");
			}
		}

		// a level or slice the texture does not have is refused, and the error names the attachment
		{
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA8Unorm, side, side, false);
			descriptor.usage = Indium::TextureUsage::RenderTarget | Indium::TextureUsage::ShaderRead;
			auto plain = device->newTexture(descriptor);
			descriptor.textureType = Indium::TextureType::e2DArray;
			descriptor.arrayLength = 4;
			auto array = device->newTexture(descriptor);
			// the error of a pass with `texture` as its second color attachment, or "" when it renders
			auto refusal = [&](const std::shared_ptr<Indium::Texture>& texture, size_t level, size_t slice, size_t layers = 0) {
				Indium::RenderPassDescriptor pass {};
				pass.renderTargetArrayLength = layers;
				pass.colorAttachments.resize(2);
				pass.colorAttachments[1].texture = texture;
				pass.colorAttachments[1].level = level;
				pass.colorAttachments[1].slice = slice;
				pass.colorAttachments[1].loadAction = Indium::LoadAction::Clear;
				pass.colorAttachments[1].storeAction = Indium::StoreAction::Store;
				auto commandBuffer = queue->commandBuffer();
				try {
					auto encoder = commandBuffer->renderCommandEncoder(pass);
					encoder->endEncoding();
				} catch (const std::runtime_error& e) {
					return std::string(e.what());
				}
				commandBuffer->commit();
				commandBuffer->waitUntilCompleted();
				return std::string();
			};
			report(refusal(array, 0, 3).empty(), "the last slice of an array is rendered to");
			report(refusal(array, 0, 4) == "The color attachment 1 of a render pass names level 0, slice 4 of a texture with 1 levels and 4 slices",
				"a slice past the last is refused, with the attachment and what the texture has");
			report(refusal(array, 0, 7, 2).find("slice 7") != std::string::npos, "also in a pass that renders to several layers");
			report(refusal(array, 1, 0).find("level 1, slice 0") != std::string::npos, "a level the texture does not have is refused");
			report(refusal(plain, 0, 1).find("level 0, slice 1") != std::string::npos, "a slice of a texture that has none is refused");
		}

		Indium::DynamicVK::vkCreateImageView.pointer = reinterpret_cast<void*>(originalCreateImageView);
		Indium::DynamicVK::vkCreateFramebuffer.pointer = reinterpret_cast<void*>(originalCreateFramebuffer);

		keepPollingDevice = false;
		device->wakeupEventLoop();
		devicePollingThread.join();
	}

	Indium::finit();
	return failures ? 1 : 0;
}
