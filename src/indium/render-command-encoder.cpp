#include <indium/render-command-encoder.private.hpp>
#include <indium/tile-render-pipeline.private.hpp>
#include <indium/tile-attachment-copy.private.hpp>
#include <indium/command-buffer.private.hpp>
#include <indium/render-pass.hpp>
#include <indium/command-queue.private.hpp>
#include <indium/device.private.hpp>
#include <indium/event.private.hpp>
#include <indium/texture.private.hpp>
#include <indium/render-pipeline.private.hpp>
#include <indium/types.private.hpp>
#include <indium/tessellation.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/library.private.hpp>
#include <indium/sampler.private.hpp>
#include <indium/depth-stencil.private.hpp>
#include <indium/command-encoder.private.hpp>
#include <indium/blit-command-encoder.hpp>
#include <indium/visibility-results.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/pipeline-timing.private.hpp>
#include <indium/counter.private.hpp>
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>

Indium::RenderCommandEncoder::~RenderCommandEncoder() {};

Indium::PrivateRenderCommandEncoder::PrivateRenderCommandEncoder(std::shared_ptr<PrivateCommandBuffer> commandBuffer, const RenderPassDescriptor& inDescriptor):
	_privateCommandBuffer(commandBuffer),
	_descriptor(inDescriptor),
	_privateDevice(commandBuffer->privateDevice()),
	_descriptorPools(_privateDevice->device())
{
	auto buf = _privateCommandBuffer.lock();

	auto vkDevice = _privateDevice->device();
	auto vkCmdBuf = buf->commandBuffer();
	_tracked = buf->hazardsTracked();

	// An attachment is one level of one slice of its texture (colorAttachments[n].level and .slice), but the
	// framebuffer takes the image view of the whole texture: all six faces of a cube, every level of a mipmapped
	// texture, all slices of an array. A pass that renders to face 3 of a cube would render to its first layer, and
	// one that renders to a level above 0 to level 0. Attach a view of the level and slice instead. A pass with
	// renderTargetArrayLength > 1 renders to that many layers, taken to start at the attachment's slice, so its view
	// is an array view of them; an attachment that is resolved takes no level or slice.
	// Only two-dimensional textures, cubes and arrays of them have such a view. A texture of another type (3D, where
	// the attachment names a depth plane, or 1D) is attached whole, as every attachment was before.
	// `which` names the attachment in the error for a level or slice the texture does not have.
	auto attachSubresource = [&](auto& attachment, bool resolves, const std::string& which) {
		if (!attachment.texture || resolves) {
			return;
		}
		auto type = attachment.texture->textureType();
		bool hasSlices = type == TextureType::eCube || type == TextureType::eCubeArray || type == TextureType::e2DArray || type == TextureType::e2DMultisampleArray;
		if (!hasSlices && type != TextureType::e2D && type != TextureType::e2DMultisample) {
			return;
		}
		size_t slices = hasSlices ? std::dynamic_pointer_cast<PrivateTexture>(attachment.texture)->vulkanArrayLength() : 1;
		if (attachment.level >= attachment.texture->mipmapLevelCount() || attachment.slice >= slices) {
			throw std::runtime_error("The " + which + " of a render pass names level " + std::to_string(attachment.level) + ", slice " +
				std::to_string(attachment.slice) + " of a texture with " + std::to_string(attachment.texture->mipmapLevelCount()) +
				" levels and " + std::to_string(slices) + " slices");
		}
		bool layered = hasSlices && _descriptor.renderTargetArrayLength > 1;
		size_t layers = layered ? std::min(_descriptor.renderTargetArrayLength, slices - attachment.slice) : 1;
		bool wholeTexture = attachment.level == 0 && attachment.slice == 0 && attachment.texture->mipmapLevelCount() == 1 &&
			(!hasSlices || (layered && layers == slices));
		if (wholeTexture) {
			return;
		}
		auto viewType = attachment.texture->sampleCount() > 1
			? (layered ? TextureType::e2DMultisampleArray : TextureType::e2DMultisample)
			: (layered ? TextureType::e2DArray : TextureType::e2D);
		auto view = attachment.texture->newTextureView(attachment.texture->pixelFormat(), viewType, Range<size_t> { attachment.level, 1 }, Range<size_t> { attachment.slice, layers });
		if (!view) {
			throw std::runtime_error("The texture of a render pass attachment has no view of its level and slice");
		}
		attachment.texture = view;
		attachment.level = 0;
		attachment.slice = 0;
	};
	for (size_t i = 0; i < _descriptor.colorAttachments.size(); ++i) {
		auto& color = _descriptor.colorAttachments[i];
		attachSubresource(color, color.storeAction == StoreAction::MultisampleResolve || color.storeAction == StoreAction::StoreAndMultisampleResolve, "color attachment " + std::to_string(i));
		// A resolve texture is attached too, and its level 0 and slice 0 are the only ones a resolve may name (see
		// below). A framebuffer attachment is a single level, so a texture with more levels or slices is attached as a
		// view of that one.
		bool resolves = color.storeAction == StoreAction::MultisampleResolve || color.storeAction == StoreAction::StoreAndMultisampleResolve;
		if (resolves && color.resolveTexture && color.resolveLevel == 0 && color.resolveSlice == 0 &&
			color.resolveTexture->textureType() == TextureType::e2D && color.resolveTexture->mipmapLevelCount() > 1) {
			auto view = color.resolveTexture->newTextureView(color.resolveTexture->pixelFormat(), TextureType::e2D, Range<size_t> { 0, 1 }, Range<size_t> { 0, 1 });
			if (!view) {
				throw std::runtime_error("The resolve texture of color attachment " + std::to_string(i) + " has no view of its first level");
			}
			color.resolveTexture = view;
		}
	}
	if (_descriptor.depthAttachment) {
		attachSubresource(*_descriptor.depthAttachment, false, "depth attachment");
	}
	if (_descriptor.stencilAttachment) {
		attachSubresource(*_descriptor.stencilAttachment, false, "stencil attachment");
	}
	const auto& descriptor = _descriptor;

	// A pass may have no color attachments (a depth-only pass) and gaps between them; unused color
	// attachments stay in the subpass as VK_ATTACHMENT_UNUSED so the pipeline's indices still match.
	// Depth and stencil share one Vulkan attachment, so when both are given they must be the same image. Each has a
	// view of its own by now, which starts at the level and slice it names; when those differ the pass renders both to
	// the depth attachment's, because one attachment cannot be two subresources. Code that sets the slice of the
	// depth attachment only is the likely case, and it rendered (to slice 0) before attachments named a slice at all.
	auto depthStencilTexture = descriptor.depthAttachment ? descriptor.depthAttachment->texture :
		(descriptor.stencilAttachment ? descriptor.stencilAttachment->texture : nullptr);
	if (descriptor.depthAttachment && descriptor.stencilAttachment && descriptor.depthAttachment->texture != descriptor.stencilAttachment->texture) {
		auto depthImage = std::dynamic_pointer_cast<PrivateTexture>(descriptor.depthAttachment->texture);
		auto stencilImage = std::dynamic_pointer_cast<PrivateTexture>(descriptor.stencilAttachment->texture);
		if (!depthImage || !stencilImage || depthImage->image() != stencilImage->image()) {
			throw std::runtime_error("Separate depth and stencil textures are unsupported");
		}
		if (depthImage->imageBaseLevel() != stencilImage->imageBaseLevel() || depthImage->imageBaseLayer() != stencilImage->imageBaseLayer()) {
			static std::once_flag warned;
			std::call_once(warned, [&] {
				fprintf(stderr, "Indium: a render pass has its depth attachment at level %zu, slice %zu and its stencil attachment at "
					"level %zu, slice %zu of one texture; both are rendered to the depth attachment's (said once)\n",
					depthImage->imageBaseLevel(), depthImage->imageBaseLayer(), stencilImage->imageBaseLevel(), stencilImage->imageBaseLayer());
			});
			_descriptor.stencilAttachment->texture = descriptor.depthAttachment->texture;
		}
	}

	std::shared_ptr<Texture> firstTexture;
	for (const auto& color: descriptor.colorAttachments) {
		if (color.texture) {
			firstTexture = color.texture;
			break;
		}
	}
	if (!firstTexture) {
		firstTexture = depthStencilTexture;
	}
	if (!firstTexture && (descriptor.renderTargetWidth == 0 || descriptor.renderTargetHeight == 0)) {
		return;
	}
	auto resolvesColor = [](const auto& color) {
		return color.texture && (color.storeAction == StoreAction::MultisampleResolve || color.storeAction == StoreAction::StoreAndMultisampleResolve);
	};
	for (const auto& color : descriptor.colorAttachments) {
		_resolvedInPass.push_back(resolvesColor(color));
		if (!color.texture) {
			continue;
		}
		if (color.texture->sampleCount() != firstTexture->sampleCount()) {
			throw std::runtime_error("Render pass color sample counts must match");
		}
		if (resolvesColor(color)) {
			if (!color.resolveTexture || color.texture->sampleCount() == 1 || color.resolveTexture->sampleCount() != 1 ||
				color.resolveTexture->pixelFormat() != color.texture->pixelFormat() ||
				color.resolveTexture->width() != color.texture->width() || color.resolveTexture->height() != color.texture->height()) {
				throw std::runtime_error("Color resolve requires matching multisample source and single-sample destination");
			}
			if (color.level || color.slice || color.depthPlane || color.resolveLevel || color.resolveSlice || color.resolveDepthPlane) {
				throw std::runtime_error("Color resolve subresources are not supported");
			}
		}
	}
	if (depthStencilTexture && depthStencilTexture->sampleCount() != firstTexture->sampleCount()) {
		throw std::runtime_error("Render pass depth and color sample counts must match");
	}
	std::vector<VkClearValue> clearValues;

	for (const auto& color: descriptor.colorAttachments) {
		if (!color.texture) {
			continue;
		}
		auto clearColor = color.clearColor;
		VkClearValue clearValue {};
		clearValue.color.float32[0] = clearColor.red;
		clearValue.color.float32[1] = clearColor.green;
		clearValue.color.float32[2] = clearColor.blue;
		clearValue.color.float32[3] = clearColor.alpha;
		if (color.texture->pixelFormat() == PixelFormat::A8Unorm && !_privateDevice->nativeA8UnormEnabled()) {
			// an A8Unorm texture stored as R8 keeps its alpha in the red channel
			clearValue.color.float32[0] = clearColor.alpha;
		}
		if (pixelFormatIsExtendedRange(color.texture->pixelFormat())) {
			// the texture holds what its codes stand for, which the clear color is rounded to
			ExtendedRange::quantizeTexel(color.texture->pixelFormat(), clearValue.color.float32);
		}
		clearValues.push_back(clearValue);

		// TODO: distinguish between read-only and read-write textures
		_readWriteTextures.push_back(color.texture);
		if (resolvesColor(color)) _readWriteTextures.push_back(color.resolveTexture);
	}

	if (depthStencilTexture) {
		VkClearValue clearValue {};
		clearValue.depthStencil.depth = descriptor.depthAttachment ? descriptor.depthAttachment->clearDepth : 1.0;
		clearValue.depthStencil.stencil = descriptor.stencilAttachment ? descriptor.stencilAttachment->clearStencil : 0;
		clearValues.push_back(clearValue);
		_readWriteTextures.push_back(depthStencilTexture);
	}

	_depthStencilTexture = depthStencilTexture;
	_firstTexture = firstTexture;
	_clearValues = clearValues;
	beginRenderPass(false, false);

	if (auto visibilityBuffer = std::dynamic_pointer_cast<PrivateBuffer>(descriptor.visibilityResultBuffer); visibilityBuffer && VisibilityResults::supported(_privateDevice)) {
		_visibilityResults = std::make_unique<VisibilityResults>(_privateDevice, visibilityBuffer);
	}

	applyDefaultState();
};

void Indium::PrivateRenderCommandEncoder::beginRenderPass(bool withInputAttachments, bool resume) {
	auto buf = _privateCommandBuffer.lock();
	const auto& descriptor = _descriptor;
	auto vkDevice = _privateDevice->device();
	auto vkCmdBuf = buf->commandBuffer();
	const auto& depthStencilTexture = _depthStencilTexture;
	const auto& firstTexture = _firstTexture;
	const auto& clearValues = _clearValues;
	auto resolvesColor = [](const auto& color) {
		return color.texture && (color.storeAction == StoreAction::MultisampleResolve || color.storeAction == StoreAction::StoreAndMultisampleResolve);
	};

	std::vector<VkAttachmentDescription> renderPassAttachments;
	std::vector<VkSubpassDescription> subpasses;
	std::vector<VkSubpassDependency> dependencies;

	// Only an explicit (or default) Clear may discard an attachment's contents. Metal leaves the
	// contents undefined after DontCare, so preserving them is conforming, and it is what code that
	// resumes a pass with Load after a DontCare pass in between sees on macOS. Vulkan's DONT_CARE with
	// an UNDEFINED initial layout lets the driver throw the contents away instead. For the same
	// reason every attachment is stored.
	for (const auto& color: descriptor.colorAttachments) {
		if (!color.texture) {
			continue;
		}
		auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(color.texture);
		bool clear = !resume && loadActionToVkAttachmentLoadOp(color.loadAction, true) == VK_ATTACHMENT_LOAD_OP_CLEAR;
		VkAttachmentDescription desc {};
		desc.format = _privateDevice->textureVkFormat(color.texture->pixelFormat());
		desc.samples = sampleCountToVk(color.texture->sampleCount());
		desc.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		desc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		desc.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		desc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		desc.initialLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : privateTexture->imageLayout();
		desc.finalLayout = privateTexture->imageLayout();
		renderPassAttachments.push_back(desc);
	}

	if (depthStencilTexture) {
		auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(depthStencilTexture);
		auto format = privateTexture->pixelFormat();
		bool hasDepth = format != PixelFormat::Stencil8 && format != PixelFormat::X32_Stencil8 && format != PixelFormat::X24_Stencil8;
		bool hasStencil = format == PixelFormat::Stencil8 || format == PixelFormat::X32_Stencil8 || format == PixelFormat::X24_Stencil8 ||
			format == PixelFormat::Depth24Unorm_Stencil8 || format == PixelFormat::Depth32Float_Stencil8;
		// an aspect the pass does not attach is preserved
		auto clears = [](const auto& attachment) {
			return attachment && loadActionToVkAttachmentLoadOp(attachment->loadAction, false) == VK_ATTACHMENT_LOAD_OP_CLEAR;
		};
		bool clearDepth = !resume && clears(descriptor.depthAttachment);
		bool clearStencil = !resume && clears(descriptor.stencilAttachment);

		VkAttachmentDescription desc {};
		desc.format = pixelFormatToVkFormat(format);
		desc.samples = sampleCountToVk(privateTexture->sampleCount());
		desc.loadOp = clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		desc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		desc.stencilLoadOp = clearStencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		desc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
		desc.initialLayout = ((clearDepth || !hasDepth) && (clearStencil || !hasStencil)) ? VK_IMAGE_LAYOUT_UNDEFINED : privateTexture->imageLayout();
		desc.finalLayout = privateTexture->imageLayout();
		renderPassAttachments.push_back(desc);
	}

	std::vector<VkAttachmentReference> colorAttachments;
	// framebuffer fetch: the color attachments a fragment function reads, by color attachment index. Only a pass
	// that a pipeline reading one is set in has them (see enableInputAttachments()); the others have no input
	// attachment references, and no dependency for them.
	std::vector<VkAttachmentReference> inputAttachments;
	VkAttachmentReference depthStencilAttachment {};

	size_t index = 0;
	for (const auto& color: descriptor.colorAttachments) {
		VkAttachmentReference ref {};
		ref.attachment = color.texture ? index++ : VK_ATTACHMENT_UNUSED;
		ref.layout = VK_IMAGE_LAYOUT_GENERAL;
		colorAttachments.push_back(ref);

		VkAttachmentReference inputRef { VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL };
		if (withInputAttachments && color.texture &&
			std::dynamic_pointer_cast<PrivateTexture>(color.texture)->canBeInputAttachment()) {
			inputRef.attachment = ref.attachment;
		}
		inputAttachments.push_back(inputRef);
	}

	if (depthStencilTexture) {
		depthStencilAttachment.attachment = index;
		depthStencilAttachment.layout = VK_IMAGE_LAYOUT_GENERAL;
		++index;
	}

	std::vector<VkAttachmentReference> resolveAttachments;
	for (const auto& color : descriptor.colorAttachments) {
		VkAttachmentReference ref { VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL };
		if (resolvesColor(color)) {
			auto texture = std::dynamic_pointer_cast<PrivateTexture>(color.resolveTexture);
			ref.attachment = renderPassAttachments.size();
			VkAttachmentDescription desc {};
			desc.format = _privateDevice->textureVkFormat(texture->pixelFormat());
			desc.samples = VK_SAMPLE_COUNT_1_BIT;
			desc.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			desc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			desc.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			desc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			desc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			desc.finalLayout = texture->imageLayout();
			renderPassAttachments.push_back(desc);
		}
		resolveAttachments.push_back(ref);
	}

	// The layout transition of an attachment at the start of the pass (from UNDEFINED when the attachment is
	// cleared) and its load happen in the pass, so they have to be ordered after what earlier passes wrote to
	// the attachments; the implicit external dependency has no source access and orders nothing.
	{
		auto& external = dependencies.emplace_back();
		external.srcSubpass = VK_SUBPASS_EXTERNAL;
		external.dstSubpass = 0;
		external.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		external.dstStageMask = external.srcStageMask;
		external.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		external.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		if (withInputAttachments) {
			// what an earlier pass wrote to the attachments is also read by the fragment shaders as input attachments
			external.dstStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
			external.dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
		}
	}

	// memoryBarrier() records pipeline barriers inside the pass, which Vulkan only allows when they
	// match a self-dependency of the subpass: one between fragment work (framebuffer-local) and one
	// from vertex work to anything after it. The render-target barrier scope covers the depth attachment too (see
	// memoryBarrier), so the fragment dependency has the depth-test stages and depth access as well.
	{
		auto& fragment = dependencies.emplace_back();
		fragment.srcSubpass = 0;
		fragment.dstSubpass = 0;
		fragment.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
			VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		fragment.dstStageMask = fragment.srcStageMask;
		fragment.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
			VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		fragment.dstAccessMask = fragment.srcAccessMask;
		if (withInputAttachments) {
			// the barrier before a draw that reads an input attachment (updateBindings()): color writes to input reads
			fragment.srcAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
			fragment.dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
		}
		fragment.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

		auto& vertex = dependencies.emplace_back();
		vertex.srcSubpass = 0;
		vertex.dstSubpass = 0;
		vertex.srcStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
		if (_privateDevice->tessellationShaderEnabled()) {
			vertex.srcStageMask |= VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;
		}
		if (_privateDevice->meshShaderEnabled()) {
			vertex.srcStageMask |= VK_PIPELINE_STAGE_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT;
		}
		vertex.dstStageMask = vertex.srcStageMask | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		vertex.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		vertex.dstAccessMask = vertex.srcAccessMask;
	}

	// Slots after the last one with a texture are left out: Vulkan counts references past the end as unused
	// when it compares render passes, and a pipeline's colour blend state has to have as many attachments as
	// the subpass (PrivateRenderPipelineState leaves out the slots after its last one with a pixel format).
	while (!colorAttachments.empty() && colorAttachments.back().attachment == VK_ATTACHMENT_UNUSED &&
		resolveAttachments.back().attachment == VK_ATTACHMENT_UNUSED) {
		colorAttachments.pop_back();
		resolveAttachments.pop_back();
		inputAttachments.pop_back();
	}

	auto& subpassDesc = subpasses.emplace_back();
	subpassDesc.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpassDesc.colorAttachmentCount = colorAttachments.size();
	subpassDesc.pColorAttachments = colorAttachments.data();
	subpassDesc.pResolveAttachments = resolveAttachments.data();
	if (withInputAttachments) {
		subpassDesc.inputAttachmentCount = inputAttachments.size();
		subpassDesc.pInputAttachments = inputAttachments.data();
	}
	subpassDesc.pDepthStencilAttachment = depthStencilTexture ? &depthStencilAttachment : nullptr;

	VkRenderPassCreateInfo renderPassInfo {};
	renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	renderPassInfo.attachmentCount = renderPassAttachments.size();
	renderPassInfo.pAttachments = renderPassAttachments.data();
	renderPassInfo.subpassCount = subpasses.size();
	renderPassInfo.pSubpasses = subpasses.data();
	renderPassInfo.dependencyCount = dependencies.size();
	renderPassInfo.pDependencies = dependencies.data();

	if (_renderPass && !_renderPassDeviceOwned) {
		_retiredRenderPasses.push_back(_renderPass);
	}
	_renderPass = _privateDevice->acquireRenderPass(renderPassInfo, _renderPassDeviceOwned);

	std::vector<VkImageView> framebufferAttachments;

	for (const auto& colorAttachment: descriptor.colorAttachments) {
		if (colorAttachment.texture) {
			framebufferAttachments.push_back(std::dynamic_pointer_cast<PrivateTexture>(colorAttachment.texture)->imageView());
		}
	}

	if (depthStencilTexture) {
		framebufferAttachments.push_back(std::dynamic_pointer_cast<PrivateTexture>(depthStencilTexture)->imageView());
	}

	for (const auto& color : descriptor.colorAttachments) {
		if (resolvesColor(color)) {
			framebufferAttachments.push_back(std::dynamic_pointer_cast<PrivateTexture>(color.resolveTexture)->imageView());
		}
	}

	// Attachments may differ in size. Metal renders to the area all of them cover, which renderTargetWidth and
	// renderTargetHeight may limit further, and a Vulkan framebuffer must not be larger than any of its attachments.
	size_t rtWidth = descriptor.renderTargetWidth;
	size_t rtHeight = descriptor.renderTargetHeight;
	size_t rtLayers = firstTexture ? std::dynamic_pointer_cast<PrivateTexture>(firstTexture)->vulkanArrayLength()
		: std::max<size_t>(descriptor.renderTargetArrayLength, 1);
	auto fitAttachment = [&](const std::shared_ptr<Texture>& texture) {
		if (!texture) {
			return;
		}
		rtWidth = rtWidth ? std::min<size_t>(rtWidth, texture->width()) : texture->width();
		rtHeight = rtHeight ? std::min<size_t>(rtHeight, texture->height()) : texture->height();
		rtLayers = std::min<size_t>(rtLayers, std::dynamic_pointer_cast<PrivateTexture>(texture)->vulkanArrayLength());
	};
	for (const auto& color: descriptor.colorAttachments) {
		fitAttachment(color.texture);
	}
	fitAttachment(depthStencilTexture);

	if (_framebuffer) {
		// the pass this one replaces may still be recorded against it
		_retiredFramebuffers.push_back(_framebuffer);
		_framebuffer = VK_NULL_HANDLE;
	}

	VkFramebufferCreateInfo framebufferInfo {};
	framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebufferInfo.renderPass = _renderPass;
	framebufferInfo.attachmentCount = framebufferAttachments.size();
	framebufferInfo.pAttachments = framebufferAttachments.data();
	framebufferInfo.width = std::max<size_t>(rtWidth, 1);
	framebufferInfo.height = std::max<size_t>(rtHeight, 1);
	framebufferInfo.layers = rtLayers;
	if (DynamicVK::vkCreateFramebuffer(vkDevice, &framebufferInfo, nullptr, &_framebuffer) != VK_SUCCESS) {
		// TODO
		abort();
	}

	VkRenderPassBeginInfo renderPassBeginInfo {};
	renderPassBeginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	renderPassBeginInfo.renderPass = _renderPass;
	renderPassBeginInfo.framebuffer = _framebuffer;
	renderPassBeginInfo.renderArea.extent.width = rtWidth;
	renderPassBeginInfo.renderArea.extent.height = rtHeight;
	renderPassBeginInfo.clearValueCount = clearValues.size();
	renderPassBeginInfo.pClearValues = clearValues.data();
	// Vulkan cannot tell the vertex and fragment stages apart at the edges of a pass, so both start samples are taken
	// when the pass begins and both end samples when it ends.
	if (!resume) {
		for (const auto& [index, attachment]: descriptor.sampleBufferAttachments) {
			PrivateCounterSampleBuffer::record(attachment.sampleBuffer, vkCmdBuf, attachment.startOfVertexSampleIndex, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
			PrivateCounterSampleBuffer::record(attachment.sampleBuffer, vkCmdBuf, attachment.startOfFragmentSampleIndex, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
		}
	}
	DynamicVK::vkCmdBeginRenderPass(vkCmdBuf, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);
	_defaultWidth = rtWidth;
	_defaultHeight = rtHeight;
	_inputAttachmentPass = withInputAttachments;

};


void Indium::PrivateRenderCommandEncoder::applyDefaultState() {
	auto buf = _privateCommandBuffer.lock();
	auto vkCmdBuf = buf->commandBuffer();

	setViewport(Viewport { 0, 0, static_cast<double>(_defaultWidth), static_cast<double>(_defaultHeight), 0, 1 });
	setScissorRect(ScissorRect { _defaultHeight, _defaultWidth, 0, 0 });
	setCullMode(CullMode::None);
	setFrontFacingWinding(Winding::Clockwise);

	DynamicVK::vkCmdSetDepthCompareOp(vkCmdBuf, VK_COMPARE_OP_ALWAYS);
	DynamicVK::vkCmdSetDepthBiasEnable(vkCmdBuf, false);
	DynamicVK::vkCmdSetDepthTestEnable(vkCmdBuf, false);
	DynamicVK::vkCmdSetDepthWriteEnable(vkCmdBuf, false);
	DynamicVK::vkCmdSetDepthBoundsTestEnable(vkCmdBuf, false);

	DynamicVK::vkCmdSetStencilTestEnable(vkCmdBuf, false);

	setBlendColor(0, 0, 0, 0);
	DynamicVK::vkCmdSetRasterizerDiscardEnable(vkCmdBuf, false);
};

void Indium::PrivateRenderCommandEncoder::resetState() {
	_privatePSO.reset();
	_tilePSO.reset();
	_objectThreadgroupMemoryLengths.clear();
	// endEncoding() syncs the textures any earlier command of the pass used, so those survive the reset.
	for (auto& resources: _functionResources) {
		auto used = std::move(resources.usedTextures);
		resources = {};
		resources.usedTextures = std::move(used);
	}
	_triangleFillMode = TriangleFillMode::Fill;
	_depthClipMode = DepthClipMode::Clip;
	_tessellationFactorBuffer.reset();
	_tessellationFactorBufferOffset = 0;
	_tessellationFactorInstanceStride = 0;
	_tessellationFactorScale = 1.0f;
	applyDefaultState();
	setStencilReferenceValue(0);
	setVisibilityResultMode(VisibilityResultMode::Disabled, 0);
};

Indium::PrivateRenderCommandEncoder::~PrivateRenderCommandEncoder() {
	if (_framebuffer) {
		DynamicVK::vkDestroyFramebuffer(_privateDevice->device(), _framebuffer, nullptr);
	}
	for (auto framebuffer: _retiredFramebuffers) {
		DynamicVK::vkDestroyFramebuffer(_privateDevice->device(), framebuffer, nullptr);
	}
	for (auto renderPass: _retiredRenderPasses) {
		DynamicVK::vkDestroyRenderPass(_privateDevice->device(), renderPass, nullptr);
	}
	if (_renderPass && !_renderPassDeviceOwned) {
		DynamicVK::vkDestroyRenderPass(_privateDevice->device(), _renderPass, nullptr);
	}
};

void Indium::PrivateRenderCommandEncoder::enableInputAttachments(const FunctionInfo& fragment) {
	for (const auto& binding: fragment.bindings) {
		if (binding.type != BindingType::InputAttachment) {
			continue;
		}
		// the pass has to hold what the function reads, in a form Vulkan can read back: an image made with the usage
		if (binding.index >= _descriptor.colorAttachments.size() || !_descriptor.colorAttachments[binding.index].texture) {
			throw std::runtime_error("The fragment function reads color attachment " + std::to_string(binding.index) + ", which the render pass does not have");
		}
		const auto& texture = _descriptor.colorAttachments[binding.index].texture;
		if (texture->pixelFormat() == PixelFormat::A8Unorm && !_privateDevice->nativeA8UnormEnabled()) {
			// the input attachment is the R8 image's own view, which has the byte in its red and not its alpha, and a view that
			// is an input attachment cannot be swizzled
			throw std::runtime_error("The fragment function reads color attachment " + std::to_string(binding.index) + ", an A8Unorm texture, which this device stores as R8: framebuffer fetch of it is not supported");
		}
		if (texture->sampleCount() != 1 && !_privateDevice->sampleRateShadingEnabled()) {
			throw std::runtime_error("The fragment function reads color attachment " + std::to_string(binding.index) + ", which is multisampled; this device cannot run fragment functions for each sample");
		}
		if (!std::dynamic_pointer_cast<PrivateTexture>(texture)->canBeInputAttachment()) {
			throw std::runtime_error("The fragment function reads color attachment " + std::to_string(binding.index) + ", which cannot be read as an input attachment: it is not a color render target texture of this device");
		}
	}

	if (_inputAttachmentPass) {
		return;
	}

	// Vulkan reads an attachment as an input only if the subpass names it, so the pass is ended and the rest of
	// the encoder's commands go into one that does. It keeps what the first pass drew (every attachment is
	// loaded, not cleared, and was stored) and the state the commands set carries over.
	auto buf = _privateCommandBuffer.lock();
	auto vkCmdBuf = buf->commandBuffer();
	if (_visibilityResults) {
		_visibilityResults->end(vkCmdBuf);
	}
	if (_timer) {
		_timer->end(vkCmdBuf);
		_timer.reset();
	}
	DynamicVK::vkCmdEndRenderPass(vkCmdBuf);
	beginRenderPass(true, true);
	if (_visibilityResults && _visibilityMode != VisibilityResultMode::Disabled) {
		_visibilityResults->setMode(vkCmdBuf, _visibilityMode, _visibilityOffset);
	}
};

bool Indium::PrivateRenderCommandEncoder::readsInputAttachments() const {
	if (!_privatePSO) {
		return false;
	}
	const auto& bindings = _privatePSO->fragmentFunctionInfo().bindings;
	return std::any_of(bindings.begin(), bindings.end(), [](const BindingDescriptor& binding) {
		return binding.type == BindingType::InputAttachment;
	});
};

void Indium::PrivateRenderCommandEncoder::setRenderPipelineState(const std::shared_ptr<RenderPipelineState>& renderPipelineState) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	if (auto tile = std::dynamic_pointer_cast<PrivateTileRenderPipelineState>(renderPipelineState)) {
		_tilePSO = tile;
		return;
	}
	auto pipeline = std::dynamic_pointer_cast<PrivateRenderPipelineState>(renderPipelineState);
	if (pipeline) {
		// before the pipeline is made: it is made for the render pass it is first used in
		bool reads = false;
		for (const auto& binding: pipeline->fragmentFunctionInfo().bindings) {
			reads = reads || binding.type == BindingType::InputAttachment;
		}
		if (reads) {
			enableInputAttachments(pipeline->fragmentFunctionInfo());
		}
	}
	// creating the Vulkan pipeline can throw (an output a pipeline cannot be given, see OutputClamp::alphaToRed): the encoder
	// keeps the pipeline it had until it succeeds
	if (pipeline) {
		pipeline->recreatePipeline(_renderPass, false, _inputAttachmentPass);
	}
	_privatePSO = pipeline;
	if (_privatePSO) {
		if (_privateDevice->pipelineTimingEnabled()) {
			// the draws up to the next pipeline change or the end of the pass are timed as this pipeline's
			if (!_timer) {
				_timer = std::make_shared<PipelineTimer>(_privateDevice);
				buf->addPipelineTimer(_timer);
			}
			_timer->begin(buf->commandBuffer(), _privatePSO->timingName());
		}
	}
};

void Indium::PrivateRenderCommandEncoder::setFrontFacingWinding(Winding frontFaceWinding) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	DynamicVK::vkCmdSetFrontFace(buf->commandBuffer(), windingToVkFrontFace(frontFaceWinding));
};

void Indium::PrivateRenderCommandEncoder::setCullMode(CullMode cullMode) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	DynamicVK::vkCmdSetCullMode(buf->commandBuffer(), cullModeToVkCullMode(cullMode));
};

void Indium::PrivateRenderCommandEncoder::setDepthBias(float depthBias, float slopeScale, float clamp) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	auto vkCmdBuf = buf->commandBuffer();
	DynamicVK::vkCmdSetDepthBiasEnable(vkCmdBuf, true);
	DynamicVK::vkCmdSetDepthBias(vkCmdBuf, depthBias, clamp, slopeScale);
};

void Indium::PrivateRenderCommandEncoder::setDepthTestBounds(float minBound, float maxBound) {
	if (!_renderPass || !_privateDevice->depthBoundsEnabled()) return;
	auto buf = _privateCommandBuffer.lock();
	auto vkCmdBuf = buf->commandBuffer();
	// not above 1 or below 0 without VK_EXT_depth_range_unrestricted
	const float lower = std::min(std::max(minBound, 0.0f), 1.0f);
	const float upper = std::min(std::max(maxBound, 0.0f), 1.0f);
	DynamicVK::vkCmdSetDepthBounds(vkCmdBuf, lower, upper);
	DynamicVK::vkCmdSetDepthBoundsTestEnable(vkCmdBuf, lower > 0.0f || upper < 1.0f);
};

void Indium::PrivateRenderCommandEncoder::setDepthClipMode(DepthClipMode depthClipMode) {
	if (!_renderPass) return;
	// takes effect with the pipeline bound by the next draw
	_depthClipMode = depthClipMode;
};

void Indium::PrivateRenderCommandEncoder::setViewport(const Viewport& viewport) {
	setViewports(&viewport, 1);
};

void Indium::PrivateRenderCommandEncoder::setViewports(const Viewport* viewports, size_t count) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	std::vector<VkViewport> tmp;
	for (size_t i = 0; i < count; ++i) {
		const auto& viewport = viewports[i];
		VkViewport vkViewport {};
		// note: Metal's coordinates have the viewport flipped compared to Vulkan,
		//       so we use a Vulkan 1.1 feature here and just flip the Y-axis of the viewport
		//       (with a corresponding change in the origin).
		vkViewport.x = viewport.originX;
		// A negative height places Vulkan's origin at the viewport's lower edge.
		vkViewport.y = viewport.originY + viewport.height;
		vkViewport.width = viewport.width;
		vkViewport.height = -viewport.height;
		// the documentation for setViewport and setViewports states that znear and zfar must be between
		// 0 and 1 (inclusive). however, one of Apple's examples ("Creating and Sampling Textures")
		// uses a znear of -1. i haven't tested what the actual behavior is in this case, but i'm assuming
		// that the values are simply clamped to [0, 1]. the sample in question seems to work identically
		// with clamping or without clamping (which is only possible with VK_EXT_depth_range_unrestricted enabled).
		vkViewport.minDepth = std::clamp(viewport.znear, 0., 1.);
		vkViewport.maxDepth = std::clamp(viewport.zfar, 0., 1.);
		tmp.push_back(vkViewport);
	}
	DynamicVK::vkCmdSetViewportWithCount(buf->commandBuffer(), tmp.size(), tmp.data());
};

void Indium::PrivateRenderCommandEncoder::setViewports(const std::vector<Viewport>& viewports) {
	setViewports(viewports.data(), viewports.size());
};

void Indium::PrivateRenderCommandEncoder::setScissorRect(const ScissorRect& scissorRect) {
	setScissorRects(&scissorRect, 1);
};

void Indium::PrivateRenderCommandEncoder::setScissorRects(const ScissorRect* scissorRects, size_t count) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	std::vector<VkRect2D> tmp;
	for (size_t i = 0; i < count; ++i) {
		const auto& scissorRect = scissorRects[i];
		VkRect2D vkRect {};
		// Vulkan requires all rendering to stay inside the pass's render area.
		const size_t x = std::min<size_t>(scissorRect.x, _defaultWidth);
		const size_t y = std::min<size_t>(scissorRect.y, _defaultHeight);
		vkRect.offset.x = x;
		vkRect.offset.y = y;
		vkRect.extent.width = std::min<size_t>(scissorRect.width, _defaultWidth - x);
		vkRect.extent.height = std::min<size_t>(scissorRect.height, _defaultHeight - y);
		tmp.push_back(vkRect);
	}
	DynamicVK::vkCmdSetScissorWithCount(buf->commandBuffer(), tmp.size(), tmp.data());
};

void Indium::PrivateRenderCommandEncoder::setScissorRects(const std::vector<ScissorRect>& scissorRects) {
	setScissorRects(scissorRects.data(), scissorRects.size());
};

void Indium::PrivateRenderCommandEncoder::setBlendColor(float red, float green, float blue, float alpha) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	const float tmp[4] = { red, green, blue, alpha };
	DynamicVK::vkCmdSetBlendConstants(buf->commandBuffer(), tmp);
};

bool Indium::PrivateRenderCommandEncoder::updateBindings() {
	// TODO: better descriptor set resource management

	auto buf = _privateCommandBuffer.lock();

	std::vector<std::shared_ptr<Texture>> colorTextures;
	if (readsInputAttachments()) {
		// The color writes of the earlier draws of the pass have to be visible to this draw's reads of them; the pass has the
		// self-dependency for it. Draws are the unit of that order: primitives of one draw that overlap read each other's
		// writes in no defined order, which VK_EXT_rasterization_order_attachment_access would give.
		VkMemoryBarrier barrier {};
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
		DynamicVK::vkCmdPipelineBarrier(buf->commandBuffer(), VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_DEPENDENCY_BY_REGION_BIT, 1, &barrier, 0, nullptr, 0, nullptr);
		for (const auto& color: _descriptor.colorAttachments) {
			colorTextures.push_back(color.texture);
		}
	}

	if (_privatePSO->meshPipeline()) {
		auto descriptorSets = createDescriptorSets(_privatePSO->descriptorSetLayouts().layouts, _privatePSO->descriptorSetLayouts().recycler, _descriptorPools, _privateDevice,
			{ _functionResources[2], _functionResources[3], _functionResources[1] },
			{ _privatePSO->objectFunctionInfo(), _privatePSO->meshFunctionInfo(), _privatePSO->fragmentFunctionInfo() },
			_keepAliveBuffers, _scratch, &colorTextures);
		DynamicVK::vkCmdBindDescriptorSets(buf->commandBuffer(), VK_PIPELINE_BIND_POINT_GRAPHICS,
			_privatePSO->pipelineLayout(), 0, descriptorSets.size(), descriptorSets.data(), 0, nullptr);
		pushTextureFlags(buf->commandBuffer(), _privatePSO->pipelineLayout(), VK_SHADER_STAGE_TASK_BIT_EXT,
			_privatePSO->objectFunctionInfo(), _functionResources[2]);
		pushTextureFlags(buf->commandBuffer(), _privatePSO->pipelineLayout(), VK_SHADER_STAGE_MESH_BIT_EXT,
			_privatePSO->meshFunctionInfo(), _functionResources[3]);
		pushTextureFlags(buf->commandBuffer(), _privatePSO->pipelineLayout(), VK_SHADER_STAGE_FRAGMENT_BIT,
			_privatePSO->fragmentFunctionInfo(), _functionResources[1]);
	} else {
		std::array<VkDescriptorSetLayout, 2> layouts {
			_privatePSO->descriptorSetLayouts().layouts[0], _privatePSO->descriptorSetLayouts().layouts[1],
		};
		auto descriptorSets = createDescriptorSets(layouts, _privatePSO->descriptorSetLayouts().recycler, _descriptorPools, _privateDevice,
			{ _functionResources[0], _functionResources[1] },
			{ _privatePSO->vertexFunctionInfo(), _privatePSO->fragmentFunctionInfo() },
			_keepAliveBuffers, _scratch, &colorTextures);
		DynamicVK::vkCmdBindDescriptorSets(buf->commandBuffer(), VK_PIPELINE_BIND_POINT_GRAPHICS,
			_privatePSO->pipelineLayout(), 0, descriptorSets.size(), descriptorSets.data(), 0, nullptr);
		pushTextureFlags(buf->commandBuffer(), _privatePSO->pipelineLayout(), _privatePSO->tessellation()
			? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : VK_SHADER_STAGE_VERTEX_BIT,
			_privatePSO->vertexFunctionInfo(), _functionResources[0]);
		pushTextureFlags(buf->commandBuffer(), _privatePSO->pipelineLayout(), VK_SHADER_STAGE_FRAGMENT_BIT,
			_privatePSO->fragmentFunctionInfo(), _functionResources[1]);
	}
	if (_privatePSO->usesResourceHeap()) {
		auto heap = _privateDevice->resourceHeap().set();
		uint32_t set = _privatePSO->meshPipeline() ? 3 : Iridium::resourceHeapSet;
		DynamicVK::vkCmdBindDescriptorSets(buf->commandBuffer(), VK_PIPELINE_BIND_POINT_GRAPHICS,
			_privatePSO->pipelineLayout(), set, 1, &heap, 0, nullptr);
	}

	const auto& vertexInputBindings = _privatePSO->vertexInputBindings();
	const auto& fallbackSafe = _privatePSO->vertexInputFallbackSafe();
	if (vertexInputBindings.size() > 0) {
		std::vector<VkBuffer> buffers;
		std::vector<VkDeviceSize> offsets;

		buffers.resize(vertexInputBindings.size());
		offsets.resize(vertexInputBindings.size());

		for (size_t vulkanIndex = 0; vulkanIndex < vertexInputBindings.size(); ++vulkanIndex) {
			const auto& metalIndex = vertexInputBindings[vulkanIndex];

			std::shared_ptr<PrivateBuffer> privateBuffer;
			size_t offset = 0;
			if (metalIndex < _functionResources[0].buffers.size()) {
				privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(_functionResources[0].buffers[metalIndex].first);
				offset = _functionResources[0].buffers[metalIndex].second;
			}

			if (privateBuffer) {
				buffers[vulkanIndex] = privateBuffer->buffer();
				offsets[vulkanIndex] = offset + privateBuffer->bufferOffset();
			} else if (_privateDevice->nullDescriptorEnabled()) {
				// The pipeline fetches vertices from a buffer index that was never bound. A null buffer
				// reads as zero at any index, so nullDescriptor makes this safe for every layout.
				buffers[vulkanIndex] = VK_NULL_HANDLE;
				offsets[vulkanIndex] = 0;
			} else if (fallbackSafe[vulkanIndex]) {
				// Without nullDescriptor the zero-filled fallback buffer stands in, which is
				// only correct when every fetch reads the same bytes inside it.
				buffers[vulkanIndex] = std::dynamic_pointer_cast<PrivateBuffer>(_privateDevice->fallbackBuffer())->buffer();
				offsets[vulkanIndex] = 0;
			} else {
				// A fetch that advances through a buffer nobody bound would read past the end of the
				// zero buffer, which the GPU may fault on. Nothing valid can be drawn: skip the draw.
				return false;
			}
		}

		if (!_privatePSO->usesDynamicVertexStride()) {
			DynamicVK::vkCmdBindVertexBuffers(buf->commandBuffer(), 0, vertexInputBindings.size(), buffers.data(), offsets.data());
		} else {
			const auto& layoutStrides = _privatePSO->vertexInputStrides();
			const auto& extents = _privatePSO->vertexInputExtents();
			const size_t maxStride = _privateDevice->properties().limits.maxVertexInputBindingStride;
			std::vector<VkDeviceSize> strides(vertexInputBindings.size());

			for (size_t vulkanIndex = 0; vulkanIndex < vertexInputBindings.size(); ++vulkanIndex) {
				size_t stride = layoutStrides[vulkanIndex];
				if (stride == vertexStrideDynamic) {
					const auto metalIndex = vertexInputBindings[vulkanIndex];
					stride = metalIndex < _vertexStrides.size() ? _vertexStrides[metalIndex] : vertexStrideDynamic;
					// no stride was set, or one Vulkan cannot draw with: skip the draw
					if (stride > maxStride || (stride != 0 && stride < extents[vulkanIndex])) {
						return false;
					}
				}
				strides[vulkanIndex] = stride;
			}

			DynamicVK::vkCmdBindVertexBuffers2(buf->commandBuffer(), 0, vertexInputBindings.size(), buffers.data(), offsets.data(), nullptr, strides.data());
		}
	}

	noteBindings();
	return true;
};

bool Indium::PrivateRenderCommandEncoder::pushTessellationMetadata(size_t patchStart, size_t baseInstance,
	const std::shared_ptr<Buffer>& patchIndexBuffer, size_t patchIndexBufferOffset,
	const std::shared_ptr<Buffer>& controlPointIndexBuffer, size_t controlPointIndexBufferOffset) {
	if (!_privatePSO || !_privatePSO->tessellation() || !_tessellationFactorBuffer
		|| _tessellationFactorBufferOffset >= _tessellationFactorBuffer->length()
		|| _tessellationFactorInstanceStride > UINT32_MAX) return false;
	const auto& descriptor = _privatePSO->vertexDescriptor();
	TessellationDrawMetadata metadata;
	if (descriptor) for (const auto& [location, attribute]: descriptor->attributes) {
		if (attribute.format == VertexFormat::Invalid) continue;
		if (attribute.bufferIndex >= metadata.vertexBuffers.size()) return false;
		if (attribute.bufferIndex >= _functionResources[0].buffers.size()) return false;
		auto buffer = std::dynamic_pointer_cast<PrivateBuffer>(_functionResources[0].buffers[attribute.bufferIndex].first);
		if (!buffer) return false;
		auto layout = descriptor->layouts.find(attribute.bufferIndex);
		if (layout == descriptor->layouts.end()) return false;
		size_t stride = layout->second.stride;
		if (stride == vertexStrideDynamic) {
			stride = attribute.bufferIndex < _vertexStrides.size() ? _vertexStrides[attribute.bufferIndex] : vertexStrideDynamic;
			if (stride == vertexStrideDynamic) return false;
		}
		const size_t offset = _functionResources[0].buffers[attribute.bufferIndex].second;
		if (offset > buffer->length() || stride > UINT32_MAX || buffer->length() - offset > UINT32_MAX) return false;
		metadata.vertexBuffers[attribute.bufferIndex] = { buffer->gpuAddress() + offset,
			static_cast<uint32_t>(stride), static_cast<uint32_t>(buffer->length() - offset) };
		noteBuffer(buffer, offset, SIZE_MAX,
			VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT,
			VK_ACCESS_2_SHADER_READ_BIT);
	}
	auto factor = std::dynamic_pointer_cast<PrivateBuffer>(_tessellationFactorBuffer);
	_keepAliveBuffers.push_back(_tessellationFactorBuffer);
	metadata.factorAddress = factor->gpuAddress() + _tessellationFactorBufferOffset;
	metadata.factorInstanceStride = static_cast<uint32_t>(_tessellationFactorInstanceStride);
	metadata.factorScale = _tessellationFactorScale;
	metadata.patchStart = static_cast<uint32_t>(patchStart);
	metadata.baseInstance = static_cast<uint32_t>(baseInstance);
	noteBuffer(factor, _tessellationFactorBufferOffset, SIZE_MAX,
		VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
	auto address = [&](const std::shared_ptr<Buffer>& buffer, size_t offset, uint64_t& destination,
		uint64_t& destinationLength,
		VkPipelineStageFlags2 stages) {
		if (!buffer) return true;
		auto privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(buffer);
		if (!privateBuffer || offset >= privateBuffer->length()) return false;
		destination = privateBuffer->gpuAddress() + offset;
		destinationLength = privateBuffer->length() - offset;
		noteBuffer(privateBuffer, offset, SIZE_MAX, stages, VK_ACCESS_2_SHADER_READ_BIT);
		_keepAliveBuffers.push_back(buffer);
		return true;
	};
	if (!address(patchIndexBuffer, patchIndexBufferOffset, metadata.patchIndexAddress,
			metadata.patchIndexLength, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT)
		|| !address(controlPointIndexBuffer, controlPointIndexBufferOffset, metadata.controlPointIndexAddress,
			metadata.controlPointIndexLength,
			VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT)) return false;
	auto allocation = _scratch.allocateAddressTable(_privateDevice, &metadata, sizeof(metadata), _keepAliveBuffers);
	auto table = std::dynamic_pointer_cast<PrivateBuffer>(allocation.first);
	const uint64_t tableAddress = table->gpuAddress() + allocation.second;
	auto commandBuffer = _privateCommandBuffer.lock()->commandBuffer();
	DynamicVK::vkCmdPushConstants(commandBuffer, _privatePSO->pipelineLayout(),
		VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
		tessellationDrawAddressOffset, sizeof(tableAddress), &tableAddress);
	return true;
}

void Indium::PrivateRenderCommandEncoder::saveFunctionResources() {
	if (_privatePSO->meshPipeline()) {
		_savedFunctionResources[2].save(_functionResources[2]);
		_savedFunctionResources[3].save(_functionResources[3]);
	} else {
		_savedFunctionResources[0].save(_functionResources[0]);
	}
	_savedFunctionResources[1].save(_functionResources[1]);
};

void Indium::PrivateRenderCommandEncoder::noteBindings() {
	if (!_tracked) {
		return;
	}

	if (_privatePSO->meshPipeline()) {
		forEachBoundResource(_functionResources[2], _privatePSO->objectFunctionInfo(), [&](const HazardRange& range, VkAccessFlags2 access) {
			_accesses.add(range, VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT, access);
		});
		forEachBoundResource(_functionResources[3], _privatePSO->meshFunctionInfo(), [&](const HazardRange& range, VkAccessFlags2 access) {
			_accesses.add(range, VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT, access);
		});
	} else {
		forEachBoundResource(_functionResources[0], _privatePSO->vertexFunctionInfo(), [&](const HazardRange& range, VkAccessFlags2 access) {
			_accesses.add(range, _privatePSO->tessellation()
				? VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT : VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, access);
		});
	}
	forEachBoundResource(_functionResources[1], _privatePSO->fragmentFunctionInfo(), [&](const HazardRange& range, VkAccessFlags2 access) {
		_accesses.add(range, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, access);
	});

	for (auto metalIndex: _privatePSO->vertexInputBindings()) {
		if (metalIndex < _functionResources[0].buffers.size()) {
			noteBuffer(_functionResources[0].buffers[metalIndex].first, _functionResources[0].buffers[metalIndex].second, SIZE_MAX,
				VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT);
		}
	}
};

void Indium::PrivateRenderCommandEncoder::noteBuffer(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t length, VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
	auto privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(buffer);
	if (_tracked && privateBuffer && privateBuffer->hazardTrackingMode() == HazardTrackingMode::HazardTrackingModeTracked) {
		_accesses.add(privateBuffer->hazardRange(offset, length), stages, access);
	}
};

Indium::HazardTracker::Barriers Indium::PrivateRenderCommandEncoder::orderPass() {
	auto buf = _privateCommandBuffer.lock();
	auto& tracker = buf->hazards();
	HazardTracker::Barriers barriers;

	if (_waitsForFence) {
		// the pass cannot take a barrier once it has begun, so everything it waits for is ordered before all of it
		VkMemoryBarrier2 barrier {};
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
		barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
		barriers.push_back(barrier);
		tracker.noteFullBarrier();
	}

	// the attachments: loaded, blended, tested and stored by the pass
	const auto attachment = [&](const std::shared_ptr<Texture>& texture, VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
		auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
		if (privateTexture && privateTexture->hazardTrackingMode() == HazardTrackingMode::HazardTrackingModeTracked) {
			_accesses.add(privateTexture->hazardRange(), stages, access);
		}
	};
	constexpr VkPipelineStageFlags2 colorStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
	constexpr VkAccessFlags2 colorAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
	for (const auto& color: _descriptor.colorAttachments) {
		attachment(color.texture, colorStage, colorAccess);
		attachment(color.resolveTexture, colorStage, colorAccess);
	}
	constexpr VkPipelineStageFlags2 depthStage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
	constexpr VkAccessFlags2 depthAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	if (_descriptor.depthAttachment) {
		attachment(_descriptor.depthAttachment->texture, depthStage, depthAccess);
	}
	if (_descriptor.stencilAttachment) {
		attachment(_descriptor.stencilAttachment->texture, depthStage, depthAccess);
	}

	_accesses.applyTo(tracker);
	auto taken = tracker.take();
	barriers.insert(barriers.end(), taken.begin(), taken.end());
	return barriers;
};

void Indium::PrivateRenderCommandEncoder::bindPipeline(VkCommandBuffer commandBuffer, PrimitiveType primitiveType) {
	// bind the pipeline with the right topology class for this primitive; the fill mode only applies to
	// triangles, the depth clip mode to every primitive
	size_t topologyClass;
	switch (primitiveType) {
		case PrimitiveType::Point:
			topologyClass = 0;
			break;
		case PrimitiveType::Line:
		case PrimitiveType::LineStrip:
			topologyClass = 1;
			break;
		case PrimitiveType::Triangle:
		case PrimitiveType::TriangleStrip:
			topologyClass = 2;
			break;
		default:
			throw BadEnumValue();
	}
	VkPipeline pipeline = _privatePSO->pipelineFor(topologyClass, _triangleFillMode == TriangleFillMode::Lines, _depthClipMode == DepthClipMode::Clamp, _inputAttachmentPass, _renderPass);
	DynamicVK::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

	DynamicVK::vkCmdSetPrimitiveTopology(commandBuffer, _privatePSO->tessellation()
		? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : primitiveTypeToVkPrimitiveTopology(primitiveType));
	// Metal always restarts line and triangle strips at the all-ones index of an indexed draw; Vulkan only
	// when it is enabled. Lists never restart in Metal, and list restart is an optional Vulkan feature.
	bool strip = primitiveType == PrimitiveType::LineStrip || primitiveType == PrimitiveType::TriangleStrip;
	DynamicVK::vkCmdSetPrimitiveRestartEnable(commandBuffer, strip ? VK_TRUE : VK_FALSE);
};

void Indium::PrivateRenderCommandEncoder::drawPrimitives(PrimitiveType primitiveType, size_t vertexStart, size_t vertexCount, size_t instanceCount, size_t baseInstance) {
	if (!_renderPass) return;
	if (!_privatePSO) {
		return;
	}
	auto buf = _privateCommandBuffer.lock();

	bindPipeline(buf->commandBuffer(), primitiveType);

	// TODO: avoid re-binding descriptors on every draw.
	bool drawable = updateBindings();

	if (drawable) {
		DynamicVK::vkCmdDraw(buf->commandBuffer(), vertexCount, instanceCount, vertexStart, baseInstance);
	}

	// when we emit a draw call, we save the current function resources so that they stay alive until the command buffer is done.
	// A draw made with the references of the one before saves nothing (see SavedFunctionResources).
	saveFunctionResources();
};

// Metal's MTLDrawPrimitivesIndirectArguments and MTLDrawIndexedPrimitivesIndirectArguments have the field order
// and widths of VkDrawIndirectCommand and VkDrawIndexedIndirectCommand, so the buffer is handed to Vulkan as is.
static_assert(sizeof(VkDrawIndirectCommand) == 4 * sizeof(uint32_t), "indirect draw arguments are four 32-bit values");
static_assert(sizeof(VkDrawIndexedIndirectCommand) == 5 * sizeof(uint32_t), "indexed indirect draw arguments are five 32-bit values");

void Indium::PrivateRenderCommandEncoder::drawPrimitives(PrimitiveType primitiveType, const std::shared_ptr<Buffer>& indirectBuffer, size_t indirectBufferOffset) {
	if (!_renderPass) return;
	if (!_privatePSO || !indirectArgumentsFit(indirectBuffer, indirectBufferOffset, sizeof(VkDrawIndirectCommand))) {
		return;
	}
	auto buf = _privateCommandBuffer.lock();

	bindPipeline(buf->commandBuffer(), primitiveType);

	bool drawable = updateBindings();

	// the buffer has to stay alive until the command buffer has completed
	_keepAliveBuffers.push_back(indirectBuffer);

	if (drawable) {
		noteBuffer(indirectBuffer, indirectBufferOffset, sizeof(VkDrawIndirectCommand), VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
		DynamicVK::vkCmdDrawIndirect(buf->commandBuffer(), std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer)->buffer(), indirectBufferOffset + std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer)->bufferOffset(), 1, sizeof(VkDrawIndirectCommand));
	}

	// see drawPrimitives() above for why we do this
	saveFunctionResources();
};

void Indium::PrivateRenderCommandEncoder::drawPrimitives(PrimitiveType primitiveType, size_t vertexStart, size_t vertexCount, size_t instanceCount) {
	drawPrimitives(primitiveType, vertexStart, vertexCount, instanceCount, 0);
};

void Indium::PrivateRenderCommandEncoder::drawPrimitives(PrimitiveType primitiveType, size_t vertexStart, size_t vertexCount) {
	drawPrimitives(primitiveType, vertexStart, vertexCount, 1);
};

void Indium::PrivateRenderCommandEncoder::setTessellationFactorBuffer(const std::shared_ptr<Buffer>& buffer,
	size_t offset, size_t instanceStride) {
	_tessellationFactorBuffer = buffer;
	_tessellationFactorBufferOffset = offset;
	_tessellationFactorInstanceStride = instanceStride;
}

void Indium::PrivateRenderCommandEncoder::setTessellationFactorScale(float scale) {
	_tessellationFactorScale = scale;
}

void Indium::PrivateRenderCommandEncoder::drawPatches(size_t controlPointCount, size_t patchStart,
	size_t patchCount, const std::shared_ptr<Buffer>& patchIndexBuffer, size_t patchIndexBufferOffset,
	size_t instanceCount, size_t baseInstance) {
	if (!_renderPass || !_privatePSO || !_privatePSO->tessellation()
		|| (_privatePSO->tessellationControlPointCount() != 0
			&& controlPointCount != _privatePSO->tessellationControlPointCount())
		|| controlPointCount == 0 || patchStart > UINT32_MAX || baseInstance > UINT32_MAX
		|| patchCount > UINT32_MAX || instanceCount > UINT32_MAX) return;
	auto commandBuffer = _privateCommandBuffer.lock()->commandBuffer();
	bindPipeline(commandBuffer, PrimitiveType::Triangle);
	if (updateBindings() && pushTessellationMetadata(patchStart, baseInstance, patchIndexBuffer,
		patchIndexBufferOffset, nullptr, 0)) {
		DynamicVK::vkCmdDraw(commandBuffer, static_cast<uint32_t>(patchCount),
			static_cast<uint32_t>(instanceCount), static_cast<uint32_t>(patchStart),
			static_cast<uint32_t>(baseInstance));
	}
	saveFunctionResources();
}

void Indium::PrivateRenderCommandEncoder::drawIndexedPatches(size_t controlPointCount, size_t patchStart,
	size_t patchCount, const std::shared_ptr<Buffer>& patchIndexBuffer, size_t patchIndexBufferOffset,
	const std::shared_ptr<Buffer>& controlPointIndexBuffer, size_t controlPointIndexBufferOffset,
	size_t instanceCount, size_t baseInstance) {
	if (!controlPointIndexBuffer) return;
	if (!_renderPass || !_privatePSO || !_privatePSO->tessellation()
		|| (_privatePSO->tessellationControlPointCount() != 0
			&& controlPointCount != _privatePSO->tessellationControlPointCount())
		|| controlPointCount == 0 || patchStart > UINT32_MAX || baseInstance > UINT32_MAX
		|| patchCount > UINT32_MAX || instanceCount > UINT32_MAX) return;
	auto commandBuffer = _privateCommandBuffer.lock()->commandBuffer();
	bindPipeline(commandBuffer, PrimitiveType::Triangle);
	if (updateBindings() && pushTessellationMetadata(patchStart, baseInstance, patchIndexBuffer,
		patchIndexBufferOffset, controlPointIndexBuffer, controlPointIndexBufferOffset)) {
		DynamicVK::vkCmdDraw(commandBuffer, static_cast<uint32_t>(patchCount),
			static_cast<uint32_t>(instanceCount), static_cast<uint32_t>(patchStart),
			static_cast<uint32_t>(baseInstance));
	}
	saveFunctionResources();
}

void Indium::PrivateRenderCommandEncoder::drawPatches(size_t controlPointCount,
	const std::shared_ptr<Buffer>& patchIndexBuffer, size_t patchIndexBufferOffset,
	const std::shared_ptr<Buffer>& indirectBuffer, size_t indirectBufferOffset) {
	if (!_renderPass || !_privatePSO || !_privatePSO->tessellation()
		|| (_privatePSO->tessellationControlPointCount() != 0
			&& controlPointCount != _privatePSO->tessellationControlPointCount())
		|| controlPointCount == 0 || !indirectArgumentsFit(indirectBuffer, indirectBufferOffset,
			sizeof(VkDrawIndirectCommand))) return;
	auto commandBuffer = _privateCommandBuffer.lock()->commandBuffer();
	bindPipeline(commandBuffer, PrimitiveType::Triangle);
	if (updateBindings() && pushTessellationMetadata(0, 0, patchIndexBuffer, patchIndexBufferOffset,
		nullptr, 0)) {
		auto privateIndirect = std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer);
		noteBuffer(indirectBuffer, indirectBufferOffset, sizeof(VkDrawIndirectCommand),
			VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
		_keepAliveBuffers.push_back(indirectBuffer);
		DynamicVK::vkCmdDrawIndirect(commandBuffer, privateIndirect->buffer(),
			privateIndirect->bufferOffset() + indirectBufferOffset, 1, sizeof(VkDrawIndirectCommand));
	}
	saveFunctionResources();
}

void Indium::PrivateRenderCommandEncoder::drawIndexedPatches(size_t controlPointCount,
	const std::shared_ptr<Buffer>& patchIndexBuffer, size_t patchIndexBufferOffset,
	const std::shared_ptr<Buffer>& controlPointIndexBuffer, size_t controlPointIndexBufferOffset,
	const std::shared_ptr<Buffer>& indirectBuffer, size_t indirectBufferOffset) {
	if (!controlPointIndexBuffer) return;
	if (!_renderPass || !_privatePSO || !_privatePSO->tessellation()
		|| (_privatePSO->tessellationControlPointCount() != 0
			&& controlPointCount != _privatePSO->tessellationControlPointCount())
		|| controlPointCount == 0 || !indirectArgumentsFit(indirectBuffer, indirectBufferOffset,
			sizeof(VkDrawIndirectCommand))) return;
	auto commandBuffer = _privateCommandBuffer.lock()->commandBuffer();
	bindPipeline(commandBuffer, PrimitiveType::Triangle);
	if (updateBindings() && pushTessellationMetadata(0, 0, patchIndexBuffer, patchIndexBufferOffset,
		controlPointIndexBuffer, controlPointIndexBufferOffset)) {
		auto privateIndirect = std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer);
		noteBuffer(indirectBuffer, indirectBufferOffset, sizeof(VkDrawIndirectCommand),
			VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
		_keepAliveBuffers.push_back(indirectBuffer);
		DynamicVK::vkCmdDrawIndirect(commandBuffer, privateIndirect->buffer(),
			privateIndirect->bufferOffset() + indirectBufferOffset, 1, sizeof(VkDrawIndirectCommand));
	}
	saveFunctionResources();
}

void Indium::PrivateRenderCommandEncoder::setVertexBytes(const void* bytes, size_t length, size_t index) {
	auto cmdBuf = _privateCommandBuffer.lock();
	_functionResources[0].setBytes(cmdBuf->device(), _scratch, _keepAliveBuffers, bytes, length, index);
};

void Indium::PrivateRenderCommandEncoder::setColorStoreAction(StoreAction storeAction, size_t colorAttachmentIndex) {
	if (colorAttachmentIndex < _descriptor.colorAttachments.size()) {
		_descriptor.colorAttachments[colorAttachmentIndex].storeAction = storeAction;
	}
};

void Indium::PrivateRenderCommandEncoder::setColorStoreActionOptions(StoreActionOptions options, size_t colorAttachmentIndex) {
	if (colorAttachmentIndex < _descriptor.colorAttachments.size()) {
		_descriptor.colorAttachments[colorAttachmentIndex].storeActionOptions = options;
	}
};

void Indium::PrivateRenderCommandEncoder::setDepthStoreAction(StoreAction storeAction) {
	if (_descriptor.depthAttachment) {
		_descriptor.depthAttachment->storeAction = storeAction;
	}
};

void Indium::PrivateRenderCommandEncoder::setDepthStoreActionOptions(StoreActionOptions options) {
	if (_descriptor.depthAttachment) {
		_descriptor.depthAttachment->storeActionOptions = options;
	}
};

void Indium::PrivateRenderCommandEncoder::setStencilStoreAction(StoreAction storeAction) {
	if (_descriptor.stencilAttachment) {
		_descriptor.stencilAttachment->storeAction = storeAction;
	}
};

void Indium::PrivateRenderCommandEncoder::setStencilStoreActionOptions(StoreActionOptions options) {
	if (_descriptor.stencilAttachment) {
		_descriptor.stencilAttachment->storeActionOptions = options;
	}
};

// A texture in an extended-range format stores the values its codes stand for (see extended-range.private.hpp),
// so what a pass rendered to it, blending included, is rounded to codes (and into the range of the format) once
// the pass is over. Only a 2D attachment of one level and layer is rounded, and not a multisample one, which
// only shows through its resolve texture.
void Indium::PrivateRenderCommandEncoder::roundExtendedRangeAttachments(VkCommandBuffer commandBuffer) {
	std::vector<std::shared_ptr<PrivateTexture>> targets;
	auto consider = [&](const std::shared_ptr<Texture>& texture) {
		if (!texture || !pixelFormatIsExtendedRange(texture->pixelFormat()) || texture->sampleCount() != 1) {
			return;
		}
		auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
		if (!privateTexture || privateTexture->textureType() != TextureType::e2D || privateTexture->mipmapLevelCount() != 1 || privateTexture->vulkanArrayLength() != 1) {
			return;
		}
		if (std::find(targets.begin(), targets.end(), privateTexture) == targets.end()) {
			targets.push_back(privateTexture);
		}
	};
	for (const auto& color: _descriptor.colorAttachments) {
		consider(color.texture);
		consider(color.resolveTexture);
	}
	if (targets.empty()) {
		return;
	}

	auto& kernel = _privateDevice->extendedRangeKernel();

	VkMemoryBarrier before {};
	before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	before.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);

	for (const auto& target: targets) {
		VkDescriptorSet set = VK_NULL_HANDLE;
		VkDescriptorSetLayout layout = kernel.setLayout();
		_descriptorPools.allocate(&layout, 1, &set);
		kernel.record(commandBuffer, set, target->imageView(), static_cast<uint32_t>(target->width()), static_cast<uint32_t>(target->height()),
			ExtendedRangeKernel::roundingMode(target->pixelFormat()));
	}

	VkMemoryBarrier after {};
	after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	after.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
};

void Indium::PrivateRenderCommandEncoder::resolveLateColorAttachments(VkCommandBuffer commandBuffer) {
	// A resolve that the descriptor did not ask for but the store action set before the end of the pass does, as
	// with a store action left Unknown in the descriptor. Vulkan cannot resolve once the pass is over, so it is
	// a separate copy; the render pass already stored the multisample contents.
	for (size_t i = 0; i < _descriptor.colorAttachments.size() && i < _resolvedInPass.size(); ++i) {
		const auto& color = _descriptor.colorAttachments[i];
		if (_resolvedInPass[i] || !color.texture || !color.resolveTexture) {
			continue;
		}
		if (color.storeAction != StoreAction::MultisampleResolve && color.storeAction != StoreAction::StoreAndMultisampleResolve) {
			continue;
		}
		// the same restrictions as a resolve in the pass
		if (color.texture->sampleCount() == 1 || color.resolveTexture->sampleCount() != 1 ||
			color.resolveTexture->pixelFormat() != color.texture->pixelFormat() ||
			color.resolveTexture->width() != color.texture->width() || color.resolveTexture->height() != color.texture->height() ||
			color.level || color.slice || color.depthPlane || color.resolveLevel || color.resolveSlice || color.resolveDepthPlane) {
			continue;
		}
		auto source = std::dynamic_pointer_cast<PrivateTexture>(color.texture);
		auto destination = std::dynamic_pointer_cast<PrivateTexture>(color.resolveTexture);
		if (!source || !destination) {
			continue;
		}

		VkImageMemoryBarrier barriers[2] {};
		for (auto& barrier: barriers) {
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.layerCount = 1;
		}
		// the level and slice each texture's level 0 and slice 0 are in its image (a view's start in its texture)
		barriers[0].subresourceRange.baseMipLevel = source->imageBaseLevel();
		barriers[0].subresourceRange.baseArrayLayer = source->imageBaseLayer();
		barriers[1].subresourceRange.baseMipLevel = destination->imageBaseLevel();
		barriers[1].subresourceRange.baseArrayLayer = destination->imageBaseLayer();
		barriers[0].image = source->image();
		barriers[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		barriers[0].oldLayout = source->imageLayout();
		barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		barriers[1].image = destination->image();
		barriers[1].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barriers[1].oldLayout = destination->imageLayout();
		barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);

		VkImageResolve region {};
		region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.srcSubresource.mipLevel = source->imageBaseLevel();
		region.srcSubresource.baseArrayLayer = source->imageBaseLayer();
		region.srcSubresource.layerCount = 1;
		region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.dstSubresource.mipLevel = destination->imageBaseLevel();
		region.dstSubresource.baseArrayLayer = destination->imageBaseLayer();
		region.dstSubresource.layerCount = 1;
		region.extent.width = color.texture->width();
		region.extent.height = color.texture->height();
		region.extent.depth = 1;
		DynamicVK::vkCmdResolveImage(commandBuffer, source->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination->image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

		// back to the layouts the rest of the library expects, visible to everything that follows
		barriers[0].srcAccessMask = 0;
		barriers[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		barriers[0].newLayout = source->imageLayout();
		barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barriers[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		barriers[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barriers[1].newLayout = destination->imageLayout();
		DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
	}
};

void Indium::PrivateRenderCommandEncoder::endEncoding() {
	auto buf = _privateCommandBuffer.lock();
	buf->endEncoderDebugGroups();
	if (!_renderPass) {
		if (!_tracked) {
			buf->endUntrackedEncoder();
		}
		buf->endEncoderSegment({}, {}, {});
		return;
	}
	if (_visibilityResults) {
		_visibilityResults->end(buf->commandBuffer());
	}
	if (_timer) {
		_timer->end(buf->commandBuffer());
	}
	DynamicVK::vkCmdEndRenderPass(buf->commandBuffer());
	resolveLateColorAttachments(buf->commandBuffer());
	roundExtendedRangeAttachments(buf->commandBuffer());
	for (const auto& [index, attachment]: _descriptor.sampleBufferAttachments) {
		PrivateCounterSampleBuffer::record(attachment.sampleBuffer, buf->commandBuffer(), attachment.endOfVertexSampleIndex, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
		PrivateCounterSampleBuffer::record(attachment.sampleBuffer, buf->commandBuffer(), attachment.endOfFragmentSampleIndex, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
	}
	// What the pass reads has to be ordered after what came before, and a pass cannot take barriers once begun, so
	// they are known only now and recorded in front of it.
	HazardTracker::Barriers barriers;
	if (_tracked) {
		barriers = orderPass();
	} else {
		buf->endUntrackedEncoder();
	}
	if (_visibilityResults) {
		_visibilityResults->resolve(buf);
	}

	auto used = _functionResources[0].usedTextures;
	for (size_t i = 1; i < _functionResources.size(); ++i) {
		used.insert(used.end(), _functionResources[i].usedTextures.begin(), _functionResources[i].usedTextures.end());
	}
	used.insert(used.end(), _tileFunctionResources.usedTextures.begin(), _tileFunctionResources.usedTextures.end());
	used.insert(used.end(), _readOnlyTextures.begin(), _readOnlyTextures.end());
	used.insert(used.end(), _scratch.arguments.textures().begin(), _scratch.arguments.textures().end());
	buf->endEncoderSegment(used, _readWriteTextures, barriers);

	writeBackLinearAttachments(buf);
};

void Indium::PrivateRenderCommandEncoder::insertDebugSignpost(const std::string& string) {
	if (auto commandBuffer = _privateCommandBuffer.lock()) commandBuffer->encoderInsertDebugSignpost(string);
}

void Indium::PrivateRenderCommandEncoder::pushDebugGroup(const std::string& string) {
	if (auto commandBuffer = _privateCommandBuffer.lock()) commandBuffer->encoderPushDebugGroup(string);
}

void Indium::PrivateRenderCommandEncoder::popDebugGroup() {
	if (auto commandBuffer = _privateCommandBuffer.lock()) commandBuffer->encoderPopDebugGroup();
}

void Indium::PrivateRenderCommandEncoder::writeBackLinearAttachments(const std::shared_ptr<PrivateCommandBuffer>& buf) {
	std::shared_ptr<BlitCommandEncoder> blit;
	for (const auto& copy: _linearAttachmentCopies) {
		const auto& color = _descriptor.colorAttachments[copy.index];
		// a resolve is part of the pass, or follows from a store action that was set later
		const bool written = copy.resolve ? _resolvedInPass[copy.index] || color.storeAction == StoreAction::MultisampleResolve ||
			color.storeAction == StoreAction::StoreAndMultisampleResolve : color.storeAction != StoreAction::DontCare;
		if (!written) {
			continue;
		}
		if (!blit) {
			blit = buf->blitCommandEncoder();
		}
		blit->copy(copy.copy, 0, 0, Origin { 0, 0, 0 }, Size { copy.texture->width(), copy.texture->height(), 1 }, copy.texture, 0, 0, Origin { 0, 0, 0 });
	}
	if (blit) {
		blit->endEncoding();
	}
	_linearAttachmentCopies.clear();
}

void Indium::PrivateRenderCommandEncoder::setVertexBuffer(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t index) {
	_functionResources[0].setBuffer(buffer, offset, index);
};

void Indium::PrivateRenderCommandEncoder::setVertexBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers, const std::vector<size_t>& offsets, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setVertexBuffer(buffers[i], offsets[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setVertexBufferOffset(size_t offset, size_t index) {
	_functionResources[0].setBufferOffset(offset, index);
};

void Indium::PrivateRenderCommandEncoder::setVertexBufferStride(size_t stride, size_t index) {
	// far above any device's maxVertexInputBindings
	if (index >= 1024) {
		return;
	}
	if (index >= _vertexStrides.size()) {
		_vertexStrides.resize(index + 1, vertexStrideDynamic);
	}
	_vertexStrides[index] = stride;
};

void Indium::PrivateRenderCommandEncoder::setVertexSamplerState(const std::shared_ptr<SamplerState>& state, size_t index) {
	_functionResources[0].setSamplerState(state, std::nullopt, index);
};

void Indium::PrivateRenderCommandEncoder::setVertexSamplerState(const std::shared_ptr<SamplerState>& state, float lodMinClamp, float lodMaxClamp, size_t index) {
	_functionResources[0].setSamplerState(state, std::make_pair(lodMinClamp, lodMaxClamp), index);
};

void Indium::PrivateRenderCommandEncoder::setVertexSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setVertexSamplerState(states[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setVertexSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, const std::vector<float>& lodMinClamps, const std::vector<float>& lodMaxClamps, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setVertexSamplerState(states[i], lodMinClamps[i], lodMaxClamps[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setVertexTexture(const std::shared_ptr<Texture>& texture, size_t index) {
	_functionResources[0].setTexture(texture, index);
};

void Indium::PrivateRenderCommandEncoder::setVertexTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setVertexTexture(textures[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setFragmentBytes(const void* bytes, size_t length, size_t index) {
	auto cmdBuf = _privateCommandBuffer.lock();
	_functionResources[1].setBytes(cmdBuf->device(), _scratch, _keepAliveBuffers, bytes, length, index);
};

void Indium::PrivateRenderCommandEncoder::setFragmentBuffer(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t index) {
	_functionResources[1].setBuffer(buffer, offset, index);
};

void Indium::PrivateRenderCommandEncoder::setFragmentBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers, const std::vector<size_t>& offsets, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setFragmentBuffer(buffers[i], offsets[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setFragmentBufferOffset(size_t offset, size_t index) {
	_functionResources[1].setBufferOffset(offset, index);
};

void Indium::PrivateRenderCommandEncoder::setFragmentSamplerState(const std::shared_ptr<SamplerState>& state, size_t index) {
	_functionResources[1].setSamplerState(state, std::nullopt, index);
};

void Indium::PrivateRenderCommandEncoder::setFragmentSamplerState(const std::shared_ptr<SamplerState>& state, float lodMinClamp, float lodMaxClamp, size_t index) {
	_functionResources[1].setSamplerState(state, std::make_pair(lodMinClamp, lodMaxClamp), index);
};

void Indium::PrivateRenderCommandEncoder::setFragmentSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setFragmentSamplerState(states[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setFragmentSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, const std::vector<float>& lodMinClamps, const std::vector<float>& lodMaxClamps, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setFragmentSamplerState(states[i], lodMinClamps[i], lodMaxClamps[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setFragmentTexture(const std::shared_ptr<Texture>& texture, size_t index) {
	_functionResources[1].setTexture(texture, index);
};

void Indium::PrivateRenderCommandEncoder::setFragmentTextures(std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setFragmentTexture(textures[i], range.start + i);
	}
};

void Indium::PrivateRenderCommandEncoder::setTileBytes(const void* bytes, size_t length, size_t index) {
	_tileFunctionResources.setBytes(_privateDevice, _scratch, _keepAliveBuffers, bytes, length, index);
}

void Indium::PrivateRenderCommandEncoder::setTileBuffer(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t index) {
	_tileFunctionResources.setBuffer(buffer, offset, index);
}

void Indium::PrivateRenderCommandEncoder::setTileBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers, const std::vector<size_t>& offsets, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setTileBuffer(buffers[i], offsets[i], range.start + i);
	}
}

void Indium::PrivateRenderCommandEncoder::setTileBufferOffset(size_t offset, size_t index) {
	_tileFunctionResources.setBufferOffset(offset, index);
}

void Indium::PrivateRenderCommandEncoder::setTileTexture(const std::shared_ptr<Texture>& texture, size_t index) {
	_tileFunctionResources.setTexture(texture, index);
}

void Indium::PrivateRenderCommandEncoder::setTileTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setTileTexture(textures[i], range.start + i);
	}
}

void Indium::PrivateRenderCommandEncoder::setTileSamplerState(const std::shared_ptr<SamplerState>& state, size_t index) {
	_tileFunctionResources.setSamplerState(state, std::nullopt, index);
}

void Indium::PrivateRenderCommandEncoder::setTileSamplerState(const std::shared_ptr<SamplerState>& state, float lodMinClamp, float lodMaxClamp, size_t index) {
	_tileFunctionResources.setSamplerState(state, std::make_pair(lodMinClamp, lodMaxClamp), index);
}

void Indium::PrivateRenderCommandEncoder::setTileSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setTileSamplerState(states[i], range.start + i);
	}
}

void Indium::PrivateRenderCommandEncoder::setTileSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, const std::vector<float>& lodMinClamps, const std::vector<float>& lodMaxClamps, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) {
		setTileSamplerState(states[i], lodMinClamps[i], lodMaxClamps[i], range.start + i);
	}
}

void Indium::PrivateRenderCommandEncoder::setTileThreadgroupMemoryLength(size_t length, size_t offset, size_t index) {
	if (offset > SIZE_MAX - length) {
		throw std::invalid_argument("Tile threadgroup memory range overflows size_t");
	}
	_tileThreadgroupMemoryLengths[index] = offset + length;
}

size_t Indium::PrivateRenderCommandEncoder::tileWidth() const {
	return _descriptor.tileWidth ? _descriptor.tileWidth : std::min<size_t>(32, _defaultWidth);
}

size_t Indium::PrivateRenderCommandEncoder::tileHeight() const {
	return _descriptor.tileHeight ? _descriptor.tileHeight : std::min<size_t>(32, _defaultHeight);
}

void Indium::PrivateRenderCommandEncoder::dispatchThreadsPerTile(Size threadsPerTile) {
	if (!_renderPass || !_tilePSO) {
		throw std::invalid_argument("A tile pipeline must be set before dispatchThreadsPerTile");
	}
	if (!threadsPerTile.width || !threadsPerTile.height || threadsPerTile.depth != 1) {
		throw std::invalid_argument("Tile threadgroup dimensions must be nonzero and two-dimensional");
	}
	if (_descriptor.renderTargetArrayLength > 1) {
		throw std::invalid_argument("Layered tile render passes are not covered by the Metal tile-function documentation");
	}
	const size_t width = tileWidth();
	const size_t height = tileHeight();
	if (_tilePSO->threadgroupSizeMatchesTileSize() &&
		(threadsPerTile.width != width || threadsPerTile.height != height)) {
		throw std::invalid_argument("The tile pipeline requires its threadgroup size to match the render-pass tile size");
	}
	// The lowered shader uses the workgroup size to locate each tile in the attachments.
	if ((threadsPerTile.width != width && _defaultWidth > width) ||
		(threadsPerTile.height != height && _defaultHeight > height)) {
		throw std::invalid_argument("Implicit imageblocks require matching dispatch and tile dimensions along axes with multiple tiles");
	}

	auto compute = _tilePSO->computePipeline();
	const auto& function = compute->functionInfo();
	std::vector<std::pair<std::shared_ptr<PrivateTexture>, std::shared_ptr<PrivateTexture>>> copies;
	for (const auto& attachment: function.tileAttachments) {
		if (attachment.attachment >= _descriptor.colorAttachments.size() || !_descriptor.colorAttachments[attachment.attachment].texture) {
			throw std::invalid_argument("The render pass does not have tile attachment " + std::to_string(attachment.attachment));
		}
		auto texture = std::dynamic_pointer_cast<PrivateTexture>(_descriptor.colorAttachments[attachment.attachment].texture);
		if (texture->textureType() != TextureType::e2D || texture->sampleCount() != 1) {
			throw std::invalid_argument("Tile attachments require a single-sample 2D image view");
		}
		if (texture->pixelFormat() != _tilePSO->colorAttachments()[attachment.attachment]) {
			throw std::invalid_argument("The render pass and tile pipeline must use the same attachment format");
		}
		const auto required = _tilePSO->storageRequirements();
		if (!(texture->imageUsage() & VK_IMAGE_USAGE_STORAGE_BIT) || (required & ~texture->storageImageFormatFeatures())) {
			auto& scratch = _tileAttachmentScratch[attachment.attachment];
			if (!scratch) scratch = newTileAttachmentScratch(*_privateDevice, *texture, required);
			copies.emplace_back(texture, scratch);
			texture = scratch;
		}
		_tileFunctionResources.setTexture(texture, attachment.textureIndex);
	}
	auto variant = compute->createPipeline(threadsPerTile, _tileThreadgroupMemoryLengths);
	std::array<VkDescriptorSet, 1> sets = createDescriptorSets(compute->descriptorSetLayouts().layouts, compute->descriptorSetLayouts().recycler, _descriptorPools, _privateDevice,
		{ _tileFunctionResources }, { function }, _keepAliveBuffers, _scratch, nullptr, compute->imageblockStorageFormatRequirements());
	_savedTilePipelines.push_back(variant);

	auto buf = _privateCommandBuffer.lock();
	auto commandBuffer = buf->commandBuffer();
	if (_visibilityResults) {
		_visibilityResults->end(commandBuffer);
	}
	if (_timer) {
		_timer->end(commandBuffer);
		_timer.reset();
	}
	DynamicVK::vkCmdEndRenderPass(commandBuffer);

	VkMemoryBarrier before {};
	before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	VkPipelineStageFlags destinationStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	if (!copies.empty()) {
		before.dstAccessMask |= VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		destinationStages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	}
	DynamicVK::vkCmdPipelineBarrier(commandBuffer,
		VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		destinationStages, 0, 1, &before, 0, nullptr, 0, nullptr);
	for (const auto& [attachment, scratch]: copies) {
		copyTileAttachment(commandBuffer, *attachment, *scratch);
	}
	if (!copies.empty()) {
		tileAttachmentCopyBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	}

	DynamicVK::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, variant->pipeline);
	DynamicVK::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, compute->layout(), 0, sets.size(), sets.data(), 0, nullptr);
	if (compute->usesResourceHeap()) {
		auto heap = _privateDevice->resourceHeap().set();
		DynamicVK::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, compute->layout(), Iridium::resourceHeapSet, 1, &heap, 0, nullptr);
	}
	pushTextureFlags(commandBuffer, compute->layout(), VK_SHADER_STAGE_COMPUTE_BIT, compute->functionInfo(), _tileFunctionResources);

	auto roundedUp = [](size_t value, size_t divisor) { return value / divisor + (value % divisor != 0); };
	DynamicVK::vkCmdDispatch(commandBuffer, roundedUp(_defaultWidth, width), roundedUp(_defaultHeight, height), 1);
	_savedTileFunctionResources.save(_tileFunctionResources);
	if (_tracked) {
		forEachBoundResource(_tileFunctionResources, function, [&](const HazardRange& range, VkAccessFlags2 access) {
			_accesses.add(range, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, access);
		});
		for (const auto& copy: copies) {
			_accesses.add(copy.first->hazardRange(), VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
		}
	}
	if (!copies.empty()) {
		// Unwritten texels still hold the data from the incoming copy.
		tileAttachmentCopyBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
		for (const auto& [attachment, scratch]: copies) {
			copyTileAttachment(commandBuffer, *scratch, *attachment);
		}
	}

	VkMemoryBarrier after {};
	after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	after.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	after.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	VkPipelineStageFlags sourceStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	if (!copies.empty()) {
		after.srcAccessMask |= VK_ACCESS_TRANSFER_WRITE_BIT;
		sourceStages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	}
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, sourceStages,
		VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);

	beginRenderPass(_inputAttachmentPass, true);
	if (_visibilityResults && _visibilityMode != VisibilityResultMode::Disabled) {
		_visibilityResults->setMode(commandBuffer, _visibilityMode, _visibilityOffset);
	}
}

void Indium::PrivateRenderCommandEncoder::setObjectBytes(const void* bytes, size_t length, size_t index) {
	auto commandBuffer = _privateCommandBuffer.lock();
	_functionResources[2].setBytes(commandBuffer->device(), _scratch, _keepAliveBuffers, bytes, length, index);
};

void Indium::PrivateRenderCommandEncoder::setObjectBuffer(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t index) {
	_functionResources[2].setBuffer(buffer, offset, index);
};

void Indium::PrivateRenderCommandEncoder::setObjectBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers,
	const std::vector<size_t>& offsets, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setObjectBuffer(buffers[i], offsets[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setObjectBufferOffset(size_t offset, size_t index) {
	_functionResources[2].setBufferOffset(offset, index);
};

void Indium::PrivateRenderCommandEncoder::setObjectSamplerState(const std::shared_ptr<SamplerState>& state, size_t index) {
	_functionResources[2].setSamplerState(state, std::nullopt, index);
};

void Indium::PrivateRenderCommandEncoder::setObjectSamplerState(const std::shared_ptr<SamplerState>& state,
	float lodMinClamp, float lodMaxClamp, size_t index) {
	_functionResources[2].setSamplerState(state, std::make_pair(lodMinClamp, lodMaxClamp), index);
};

void Indium::PrivateRenderCommandEncoder::setObjectSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setObjectSamplerState(states[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setObjectSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states,
	const std::vector<float>& lodMinClamps, const std::vector<float>& lodMaxClamps, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setObjectSamplerState(states[i], lodMinClamps[i], lodMaxClamps[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setObjectTexture(const std::shared_ptr<Texture>& texture, size_t index) {
	_functionResources[2].setTexture(texture, index);
};

void Indium::PrivateRenderCommandEncoder::setObjectTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setObjectTexture(textures[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setObjectThreadgroupMemoryLength(size_t length, size_t index) {
	_objectThreadgroupMemoryLengths[index] = length;
};

void Indium::PrivateRenderCommandEncoder::setMeshBytes(const void* bytes, size_t length, size_t index) {
	auto commandBuffer = _privateCommandBuffer.lock();
	_functionResources[3].setBytes(commandBuffer->device(), _scratch, _keepAliveBuffers, bytes, length, index);
};

void Indium::PrivateRenderCommandEncoder::setMeshBuffer(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t index) {
	_functionResources[3].setBuffer(buffer, offset, index);
};

void Indium::PrivateRenderCommandEncoder::setMeshBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers,
	const std::vector<size_t>& offsets, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setMeshBuffer(buffers[i], offsets[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setMeshBufferOffset(size_t offset, size_t index) {
	_functionResources[3].setBufferOffset(offset, index);
};

void Indium::PrivateRenderCommandEncoder::setMeshSamplerState(const std::shared_ptr<SamplerState>& state, size_t index) {
	_functionResources[3].setSamplerState(state, std::nullopt, index);
};

void Indium::PrivateRenderCommandEncoder::setMeshSamplerState(const std::shared_ptr<SamplerState>& state,
	float lodMinClamp, float lodMaxClamp, size_t index) {
	_functionResources[3].setSamplerState(state, std::make_pair(lodMinClamp, lodMaxClamp), index);
};

void Indium::PrivateRenderCommandEncoder::setMeshSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setMeshSamplerState(states[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setMeshSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states,
	const std::vector<float>& lodMinClamps, const std::vector<float>& lodMaxClamps, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setMeshSamplerState(states[i], lodMinClamps[i], lodMaxClamps[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::setMeshTexture(const std::shared_ptr<Texture>& texture, size_t index) {
	_functionResources[3].setTexture(texture, index);
};

void Indium::PrivateRenderCommandEncoder::setMeshTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) {
	for (size_t i = 0; i < range.length; ++i) setMeshTexture(textures[i], range.start + i);
};

void Indium::PrivateRenderCommandEncoder::drawMeshThreadgroups(Size threadgroupsPerGrid,
	Size threadsPerObjectThreadgroup, Size threadsPerMeshThreadgroup) {
	if (!_renderPass || !_privatePSO || !_privatePSO->meshPipeline()) return;
	const auto& properties = _privateDevice->meshShaderProperties();
	const uint32_t* limits = _privatePSO->hasObjectFunction()
		? properties.maxTaskWorkGroupCount : properties.maxMeshWorkGroupCount;
	uint64_t total = uint64_t { threadgroupsPerGrid.width } * threadgroupsPerGrid.height * threadgroupsPerGrid.depth;
	uint32_t totalLimit = _privatePSO->hasObjectFunction()
		? properties.maxTaskWorkGroupTotalCount : properties.maxMeshWorkGroupTotalCount;
	if (threadgroupsPerGrid.width > limits[0] || threadgroupsPerGrid.height > limits[1] ||
		threadgroupsPerGrid.depth > limits[2] || total > totalLimit) {
		throw std::invalid_argument("The mesh draw exceeds maxTaskWorkGroupCount/maxTaskWorkGroupTotalCount or maxMeshWorkGroupCount/maxMeshWorkGroupTotalCount");
	}
	auto commandBuffer = _privateCommandBuffer.lock();
	auto pipeline = _privatePSO->meshPipelineFor(threadsPerObjectThreadgroup, threadsPerMeshThreadgroup,
		_objectThreadgroupMemoryLengths, _triangleFillMode == TriangleFillMode::Lines,
		_depthClipMode == DepthClipMode::Clamp, _inputAttachmentPass, _renderPass);
	DynamicVK::vkCmdBindPipeline(commandBuffer->commandBuffer(), VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	if (updateBindings()) {
		DynamicVK::vkCmdDrawMeshTasksEXT(commandBuffer->commandBuffer(), threadgroupsPerGrid.width,
			threadgroupsPerGrid.height, threadgroupsPerGrid.depth);
	}
	saveFunctionResources();
};

void Indium::PrivateRenderCommandEncoder::drawMeshThreads(Size threadsPerGrid,
	Size threadsPerObjectThreadgroup, Size threadsPerMeshThreadgroup) {
	Size divisor = _privatePSO && _privatePSO->hasObjectFunction()
		? threadsPerObjectThreadgroup : threadsPerMeshThreadgroup;
	if (!divisor.width || !divisor.height || !divisor.depth || threadsPerGrid.width % divisor.width ||
		threadsPerGrid.height % divisor.height || threadsPerGrid.depth % divisor.depth) {
		throw std::invalid_argument("Partial mesh threadgroups are not supported");
	}
	drawMeshThreadgroups({ threadsPerGrid.width / divisor.width, threadsPerGrid.height / divisor.height,
		threadsPerGrid.depth / divisor.depth }, threadsPerObjectThreadgroup, threadsPerMeshThreadgroup);
};

void Indium::PrivateRenderCommandEncoder::drawMeshThreadgroups(const std::shared_ptr<Buffer>& indirectBuffer,
	size_t indirectBufferOffset, Size threadsPerObjectThreadgroup, Size threadsPerMeshThreadgroup) {
	if (!_renderPass || !_privatePSO || !_privatePSO->meshPipeline() ||
		!indirectArgumentsFit(indirectBuffer, indirectBufferOffset, sizeof(VkDrawMeshTasksIndirectCommandEXT))) return;
	auto commandBuffer = _privateCommandBuffer.lock();
	auto pipeline = _privatePSO->meshPipelineFor(threadsPerObjectThreadgroup, threadsPerMeshThreadgroup,
		_objectThreadgroupMemoryLengths, _triangleFillMode == TriangleFillMode::Lines,
		_depthClipMode == DepthClipMode::Clamp, _inputAttachmentPass, _renderPass);
	DynamicVK::vkCmdBindPipeline(commandBuffer->commandBuffer(), VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	_keepAliveBuffers.push_back(indirectBuffer);
	if (updateBindings()) {
		noteBuffer(indirectBuffer, indirectBufferOffset, sizeof(VkDrawMeshTasksIndirectCommandEXT),
			VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
		auto privateBuffer = std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer);
		DynamicVK::vkCmdDrawMeshTasksIndirectEXT(commandBuffer->commandBuffer(), privateBuffer->buffer(),
			privateBuffer->bufferOffset() + indirectBufferOffset, 1, sizeof(VkDrawMeshTasksIndirectCommandEXT));
	}
	saveFunctionResources();
};

void Indium::PrivateRenderCommandEncoder::drawIndexedPrimitives(PrimitiveType primitiveType, size_t indexCount, IndexType indexType, const std::shared_ptr<Buffer>& indexBuffer, size_t indexBufferOffset, size_t instanceCount, int64_t baseVertex, size_t baseInstance) {
	if (!_renderPass) return;
	if (!_privatePSO) {
		return;
	}
	auto buf = _privateCommandBuffer.lock();

	bindPipeline(buf->commandBuffer(), primitiveType);

	// TODO: avoid re-binding descriptors on every draw.
	bool drawable = updateBindings();

	// we need to keep this buffer alive until we complete the render
	_keepAliveBuffers.push_back(indexBuffer);

	auto privateIndexBuffer = std::dynamic_pointer_cast<PrivateBuffer>(indexBuffer);

	if (drawable) {
		noteBuffer(indexBuffer, indexBufferOffset, SIZE_MAX, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT);
		DynamicVK::vkCmdBindIndexBuffer(buf->commandBuffer(), privateIndexBuffer->buffer(), indexBufferOffset + privateIndexBuffer->bufferOffset(), indexTypeToVkIndexType(indexType));
		DynamicVK::vkCmdDrawIndexed(buf->commandBuffer(), indexCount, instanceCount, 0, baseVertex, baseInstance);
	}

	// see drawPrimitives() to know why we do this
	saveFunctionResources();
};

void Indium::PrivateRenderCommandEncoder::drawIndexedPrimitives(PrimitiveType primitiveType, size_t indexCount, IndexType indexType, const std::shared_ptr<Buffer>& indexBuffer, size_t indexBufferOffset, size_t instanceCount) {
	drawIndexedPrimitives(primitiveType, indexCount, indexType, indexBuffer, indexBufferOffset, instanceCount, 0, 0);
};

void Indium::PrivateRenderCommandEncoder::drawIndexedPrimitives(PrimitiveType primitiveType, size_t indexCount, IndexType indexType, const std::shared_ptr<Buffer>& indexBuffer, size_t indexBufferOffset) {
	drawIndexedPrimitives(primitiveType, indexCount, indexType, indexBuffer, indexBufferOffset, 1);
};

void Indium::PrivateRenderCommandEncoder::drawIndexedPrimitives(PrimitiveType primitiveType, IndexType indexType, const std::shared_ptr<Buffer>& indexBuffer, size_t indexBufferOffset, const std::shared_ptr<Buffer>& indirectBuffer, size_t indirectBufferOffset) {
	if (!_renderPass) return;
	if (!_privatePSO || !indexBuffer || !indirectArgumentsFit(indirectBuffer, indirectBufferOffset, sizeof(VkDrawIndexedIndirectCommand))) {
		return;
	}
	auto buf = _privateCommandBuffer.lock();

	bindPipeline(buf->commandBuffer(), primitiveType);

	bool drawable = updateBindings();

	_keepAliveBuffers.push_back(indexBuffer);
	_keepAliveBuffers.push_back(indirectBuffer);

	if (drawable) {
		noteBuffer(indexBuffer, indexBufferOffset, SIZE_MAX, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT);
		noteBuffer(indirectBuffer, indirectBufferOffset, sizeof(VkDrawIndexedIndirectCommand), VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
		DynamicVK::vkCmdBindIndexBuffer(buf->commandBuffer(), std::dynamic_pointer_cast<PrivateBuffer>(indexBuffer)->buffer(), indexBufferOffset + std::dynamic_pointer_cast<PrivateBuffer>(indexBuffer)->bufferOffset(), indexTypeToVkIndexType(indexType));
		DynamicVK::vkCmdDrawIndexedIndirect(buf->commandBuffer(), std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer)->buffer(), indirectBufferOffset + std::dynamic_pointer_cast<PrivateBuffer>(indirectBuffer)->bufferOffset(), 1, sizeof(VkDrawIndexedIndirectCommand));
	}

	// see drawPrimitives() above for why we do this
	saveFunctionResources();
};

void Indium::PrivateRenderCommandEncoder::setDepthStencilState(const std::shared_ptr<DepthStencilState>& state) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	auto privateState = std::dynamic_pointer_cast<PrivateDepthStencilState>(state);
	if (!privateState) {
		// No state is the default descriptor: the depth test always passes, nothing is written and there is no
		// stencil test.
		DynamicVK::vkCmdSetDepthWriteEnable(buf->commandBuffer(), VK_FALSE);
		DynamicVK::vkCmdSetDepthCompareOp(buf->commandBuffer(), VK_COMPARE_OP_ALWAYS);
		DynamicVK::vkCmdSetDepthTestEnable(buf->commandBuffer(), VK_FALSE);
		DynamicVK::vkCmdSetStencilTestEnable(buf->commandBuffer(), VK_FALSE);
		return;
	}
	auto& desc = privateState->descriptor();

	DynamicVK::vkCmdSetDepthWriteEnable(buf->commandBuffer(), desc.depthWriteEnabled ? VK_TRUE : VK_FALSE);
	DynamicVK::vkCmdSetDepthCompareOp(buf->commandBuffer(), compareFunctionToVkCompareOp(desc.depthCompareFunction));
	DynamicVK::vkCmdSetDepthTestEnable(buf->commandBuffer(), VK_TRUE);

	DynamicVK::vkCmdSetStencilTestEnable(buf->commandBuffer(), (desc.frontFaceStencil || desc.backFaceStencil) ? VK_TRUE : VK_FALSE);

	if (desc.frontFaceStencil || desc.backFaceStencil) {
		if (desc.frontFaceStencil) {
			DynamicVK::vkCmdSetStencilCompareMask(buf->commandBuffer(), VK_STENCIL_FACE_FRONT_BIT, desc.frontFaceStencil->readMask);
			DynamicVK::vkCmdSetStencilWriteMask(buf->commandBuffer(), VK_STENCIL_FACE_FRONT_BIT, desc.frontFaceStencil->writeMask);

			DynamicVK::vkCmdSetStencilOp(
				buf->commandBuffer(),
				VK_STENCIL_FACE_FRONT_BIT,
				stencilOperationToVkStencilOp(desc.frontFaceStencil->stencilFailureOperation),
				stencilOperationToVkStencilOp(desc.frontFaceStencil->depthStencilPassOperation),
				stencilOperationToVkStencilOp(desc.frontFaceStencil->depthFailureOperation),
				compareFunctionToVkCompareOp(desc.frontFaceStencil->stencilCompareFunction)
			);
		} else {
			DynamicVK::vkCmdSetStencilOp(buf->commandBuffer(), VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
		}
		if (desc.backFaceStencil) {
			DynamicVK::vkCmdSetStencilCompareMask(buf->commandBuffer(), VK_STENCIL_FACE_BACK_BIT, desc.backFaceStencil->readMask);
			DynamicVK::vkCmdSetStencilWriteMask(buf->commandBuffer(), VK_STENCIL_FACE_BACK_BIT, desc.backFaceStencil->writeMask);

			DynamicVK::vkCmdSetStencilOp(
				buf->commandBuffer(),
				VK_STENCIL_FACE_BACK_BIT,
				stencilOperationToVkStencilOp(desc.backFaceStencil->stencilFailureOperation),
				stencilOperationToVkStencilOp(desc.backFaceStencil->depthStencilPassOperation),
				stencilOperationToVkStencilOp(desc.backFaceStencil->depthFailureOperation),
				compareFunctionToVkCompareOp(desc.backFaceStencil->stencilCompareFunction)
			);
		} else {
			DynamicVK::vkCmdSetStencilOp(buf->commandBuffer(), VK_STENCIL_FACE_BACK_BIT, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
		}
	}
};

void Indium::PrivateRenderCommandEncoder::setTriangleFillMode(TriangleFillMode triangleFillMode) {
	if (!_renderPass) return;
	// takes effect with the pipeline bound by the next draw
	_triangleFillMode = triangleFillMode;
};

void Indium::PrivateRenderCommandEncoder::setStencilReferenceValue(uint32_t value) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	DynamicVK::vkCmdSetStencilReference(buf->commandBuffer(), VK_STENCIL_FACE_FRONT_AND_BACK, value);
};

void Indium::PrivateRenderCommandEncoder::setStencilReferenceValue(uint32_t front, uint32_t back) {
	if (!_renderPass) return;
	auto buf = _privateCommandBuffer.lock();
	DynamicVK::vkCmdSetStencilReference(buf->commandBuffer(), VK_STENCIL_FACE_FRONT_BIT, front);
	DynamicVK::vkCmdSetStencilReference(buf->commandBuffer(), VK_STENCIL_FACE_BACK_BIT, back);
};

void Indium::PrivateRenderCommandEncoder::setVisibilityResultMode(VisibilityResultMode mode, size_t offset) {
	if (!_renderPass) return;
	// without a visibility result buffer there is nowhere to write the results to
	if (_visibilityResults) {
		_visibilityMode = mode;
		_visibilityOffset = offset;
		_visibilityResults->setMode(_privateCommandBuffer.lock()->commandBuffer(), mode, offset);
	}
};

void Indium::PrivateRenderCommandEncoder::useResource(std::shared_ptr<Resource> resource, ResourceUsage usage, RenderStages stages) {
	useResources({ resource }, usage, stages);
};

static VkPipelineStageFlags2 renderStagesToVk(Indium::RenderStages stages, const Indium::PrivateDevice& device) {
	VkPipelineStageFlags2 result = 0;
	if (!!(stages & Indium::RenderStages::Vertex)) {
		result |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
		if (device.tessellationShaderEnabled()) {
			result |= VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT;
		}
	}
	if (!!(stages & Indium::RenderStages::Fragment)) {
		result |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
	}
	if (device.meshShaderEnabled() && !!(stages & Indium::RenderStages::Object)) {
		result |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
	}
	if (device.meshShaderEnabled() && !!(stages & Indium::RenderStages::Mesh)) {
		result |= VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
	}
	if (!!(stages & Indium::RenderStages::Tile)) {
		result |= VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
	}
	return result;
}

void Indium::PrivateRenderCommandEncoder::useResources(const std::vector<std::shared_ptr<Resource>>& resources, ResourceUsage usage, RenderStages stages) {
	if (auto commandBuffer = _privateCommandBuffer.lock()) {
		for (const auto& resource: resources) {
			commandBuffer->noteTextureReference(std::dynamic_pointer_cast<Texture>(resource));
			commandBuffer->retainResource(resource);
		}
	}
	// The resources are reached through memory the draws' bindings do not show, and the pass cannot take a
	// barrier once it has begun: they are ordered in front of the pass, as the draws' own resources are.
	if (!_tracked) {
		return;
	}
	auto vkStages = renderStagesToVk(stages, *_privateDevice);
	for (const auto& resource: resources) {
		addDeclaredResource(_accesses, resource, usage, vkStages);
	}
};

void Indium::PrivateRenderCommandEncoder::useResource(std::shared_ptr<Resource> resource, ResourceUsage usage) {
	useResources({ resource }, usage);
};

void Indium::PrivateRenderCommandEncoder::useResources(const std::vector<std::shared_ptr<Resource>>& resources, ResourceUsage usage) {
	// TODO: check what Metal does in this case. this is just an educated guess
	useResources(resources, usage, RenderStages::Vertex | RenderStages::Fragment | RenderStages::Tile | RenderStages::Object | RenderStages::Mesh);
};

void Indium::PrivateRenderCommandEncoder::updateFence(const std::shared_ptr<Fence>& fence, RenderStages after) {
	if (!_renderPass) return;
	// see checkFence(): nothing to record, and the stages cannot make it cheaper
	checkFence(fence, _privateDevice);
};

void Indium::PrivateRenderCommandEncoder::waitForFence(const std::shared_ptr<Fence>& fence, RenderStages before) {
	if (!_renderPass) return;
	checkFence(fence, _privateDevice);
	// the barrier cannot be recorded inside the pass: see orderPass()
	_waitsForFence = true;
};

void Indium::PrivateRenderCommandEncoder::memoryBarrier(BarrierScope scope, RenderStages after, RenderStages before) {
	if (!_renderPass) return;
	constexpr size_t knownScope = static_cast<size_t>(BarrierScope::Buffers | BarrierScope::Textures | BarrierScope::RenderTargets);
	constexpr size_t supportedStages = static_cast<size_t>(RenderStages::Vertex | RenderStages::Fragment |
		RenderStages::Object | RenderStages::Mesh);
	if (!scope || (static_cast<size_t>(scope) & ~knownScope)) {
		throw std::invalid_argument("Invalid memory barrier scope");
	}
	if (!after || !before || (static_cast<size_t>(after) & ~supportedStages) || (static_cast<size_t>(before) & ~supportedStages)) {
		throw std::invalid_argument("Unsupported memory barrier stages");
	}
	const bool meshSupported = _privateDevice->meshShaderEnabled();
	if (!meshSupported && !!((after | before) & (RenderStages::Object | RenderStages::Mesh))) {
		throw std::invalid_argument("Object and mesh barriers need VK_EXT_mesh_shader with taskShader and meshShader");
	}

	VkMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	VkPipelineStageFlags srcStages = 0;
	VkPipelineStageFlags dstStages = 0;
	VkDependencyFlags flags = 0;

	if (!!(scope & (BarrierScope::Buffers | BarrierScope::Textures))) {
		barrier.srcAccessMask |= VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask |= VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	}

	constexpr auto preFragment = RenderStages::Vertex | RenderStages::Object | RenderStages::Mesh;
	if (!!(after & preFragment) && !(after & RenderStages::Fragment)) {
		srcStages = static_cast<VkPipelineStageFlags>(renderStagesToVk(after, *_privateDevice));
		dstStages = static_cast<VkPipelineStageFlags>(renderStagesToVk(before, *_privateDevice));
		// vertex work does not write render targets
		if (!barrier.srcAccessMask) {
			return;
		}
	} else if (before == RenderStages::Fragment) {
		// the fragment stage of earlier draws (with the vertex stage, which precedes it) before
		// the fragment stage of later ones
		srcStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		if (!!(scope & BarrierScope::RenderTargets)) {
			srcStages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
			dstStages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
			// the depth attachment is a render target as well: depth writes become visible to later reads
			srcStages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
			dstStages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
			barrier.srcAccessMask |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
			barrier.dstAccessMask |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
				VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		}
		flags = VK_DEPENDENCY_BY_REGION_BIT;
	} else {
		throw std::invalid_argument("A render pass cannot order later vertex work after earlier fragment work");
	}

	auto buf = _privateCommandBuffer.lock();
	DynamicVK::vkCmdPipelineBarrier(buf->commandBuffer(), srcStages, dstStages, flags, 1, &barrier, 0, nullptr, 0, nullptr);
};

void Indium::PrivateRenderCommandEncoder::memoryBarrier(const std::vector<std::shared_ptr<Resource>>& resources, RenderStages after, RenderStages before) {
	if (!_renderPass) return;
	constexpr auto preFragment = RenderStages::Vertex | RenderStages::Object | RenderStages::Mesh;
	constexpr auto supportedStages = static_cast<size_t>(preFragment | RenderStages::Fragment);
	if (!after || !before || (static_cast<size_t>(after) & ~supportedStages) || (static_cast<size_t>(before) & ~supportedStages)) {
		return;
	}
	if (!_privateDevice->meshShaderEnabled() && !!((after | before) & (RenderStages::Object | RenderStages::Mesh))) {
		return;
	}

	// A resource that is not known here gets the wide barrier over all of them.
	// Test: render-target-depth-barrier.
	if (resources.empty() || std::any_of(resources.begin(), resources.end(), [&](const auto& resource) {
		return !resource || resource->device() != _privateDevice
			|| (!std::dynamic_pointer_cast<PrivateBuffer>(resource) && !std::dynamic_pointer_cast<PrivateTexture>(resource));
	})) {
		if (!(after & RenderStages::Fragment) || before == RenderStages::Fragment) {
			memoryBarrier(BarrierScope::Buffers | BarrierScope::Textures | BarrierScope::RenderTargets, after, before);
		}
		return;
	}

	const auto srcStages = renderStagesToVk(after, *_privateDevice);
	const auto dstStages = renderStagesToVk(before, *_privateDevice);
	std::vector<VkBufferMemoryBarrier2> buffers;
	std::vector<VkImageMemoryBarrier2> images;
	auto addBuffer = [&](PrivateBuffer& buffer, size_t offset, size_t length) {
		if (!length) return;
		auto& barrier = buffers.emplace_back();
		barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
		barrier.srcStageMask = srcStages;
		barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
		barrier.dstStageMask = dstStages;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
		if (!!(before & RenderStages::Vertex)) {
			barrier.dstStageMask |= VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
			barrier.dstAccessMask |= VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
		}
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.buffer = buffer.buffer();
		barrier.offset = buffer.bufferOffset() + offset;
		barrier.size = length;
	};
	for (const auto& resource: resources) {
		if (auto buffer = std::dynamic_pointer_cast<PrivateBuffer>(resource)) {
			addBuffer(*buffer, 0, buffer->length());
			continue;
		}
		auto texture = std::dynamic_pointer_cast<PrivateTexture>(resource);
		if (auto backing = std::dynamic_pointer_cast<PrivateBuffer>(texture->buffer())) {
			addBuffer(*backing, texture->bufferOffset(), backing->length() - texture->bufferOffset());
		}
		if (!texture->image()) continue;

		auto& barrier = images.emplace_back();
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
		barrier.srcStageMask = srcStages;
		barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
		barrier.dstStageMask = dstStages;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
		const auto aspect = pixelFormatToVkImageAspectFlags(texture->pixelFormat());
		const auto attachmentStages = aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
			: VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
		const auto attachmentWrite = aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
			: VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		if (!!(texture->usage() & TextureUsage::RenderTarget)) {
			if (!!(after & RenderStages::Fragment)) {
				barrier.srcStageMask |= attachmentStages;
				barrier.srcAccessMask |= attachmentWrite;
			}
			if (!!(before & RenderStages::Fragment)) {
				barrier.dstStageMask |= attachmentStages;
				barrier.dstAccessMask |= attachmentWrite | (aspect & VK_IMAGE_ASPECT_COLOR_BIT
					? VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
			}
		}
		barrier.oldLayout = barrier.newLayout = texture->imageLayout();
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = texture->image();
		barrier.subresourceRange = { aspect, static_cast<uint32_t>(texture->imageBaseLevel()),
			static_cast<uint32_t>(texture->mipmapLevelCount()), static_cast<uint32_t>(texture->imageBaseLayer()),
			static_cast<uint32_t>(texture->vulkanArrayLength()) };
	}
	if (buffers.empty() && images.empty()) return;

	auto commands = _privateCommandBuffer.lock();
	for (const auto& resource: resources) commands->retainResource(resource);
	auto vkCommandBuffer = commands->commandBuffer();
	if (_visibilityResults) _visibilityResults->end(vkCommandBuffer);
	// Vulkan allows resource-specific barriers only outside a traditional render pass.
	DynamicVK::vkCmdEndRenderPass(vkCommandBuffer);
	VkDependencyInfo dependency {};
	dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	dependency.bufferMemoryBarrierCount = buffers.size();
	dependency.pBufferMemoryBarriers = buffers.data();
	dependency.imageMemoryBarrierCount = images.size();
	dependency.pImageMemoryBarriers = images.data();
	DynamicVK::vkCmdPipelineBarrier2(vkCommandBuffer, &dependency);
	beginRenderPass(_inputAttachmentPass, true);
	if (_visibilityResults && _visibilityMode != VisibilityResultMode::Disabled) {
		_visibilityResults->setMode(vkCommandBuffer, _visibilityMode, _visibilityOffset);
	}
};

void Indium::PrivateRenderCommandEncoder::useHeap(const std::shared_ptr<Heap>& heap) {
	useHeap(heap, RenderStages::Vertex | RenderStages::Fragment | RenderStages::Tile | RenderStages::Object | RenderStages::Mesh);
};

void Indium::PrivateRenderCommandEncoder::useHeap(const std::shared_ptr<Heap>& heap, RenderStages stages) {
	if (_tracked) {
		addDeclaredHeap(_accesses, heap, renderStagesToVk(stages, *_privateDevice));
	}
};

void Indium::PrivateRenderCommandEncoder::useHeaps(const std::vector<std::shared_ptr<Heap>>& heaps) {
	for (const auto& heap: heaps) {
		useHeap(heap);
	}
};

void Indium::PrivateRenderCommandEncoder::useHeaps(const std::vector<std::shared_ptr<Heap>>& heaps, RenderStages stages) {
	for (const auto& heap: heaps) {
		useHeap(heap, stages);
	}
};

void Indium::PrivateRenderCommandEncoder::sampleCounters(const std::shared_ptr<CounterSampleBuffer>& sampleBuffer, size_t sampleIndex, bool barrier) {
	if (!_renderPass) return;
	// Draw boundary sampling is not offered (Device::supportsCounterSampling()): a query cannot be reset inside a
	// render pass, so there is nothing to record here.
};
