#include <indium/command-buffer.private.hpp>
#include <indium/command-queue.private.hpp>
#include <indium/device.private.hpp>
#include <indium/render-command-encoder.private.hpp>
#include <indium/parallel-render-command-encoder.private.hpp>
#include <indium/texture.private.hpp>
#include <indium/drawable.hpp>
#include <indium/blit-command-encoder.private.hpp>
#include <indium/compute-command-encoder.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/event.private.hpp>
#include <indium/external-image-ownership.private.hpp>

#include <algorithm>
#include <cassert>
#include <condition_variable>
#include <map>
#include <unordered_set>
#include <fcntl.h>
#include <unistd.h>

// a view and the texture it was made from are one image
static std::shared_ptr<Indium::Texture> rootTexture(std::shared_ptr<Indium::Texture> texture) {
	while (auto parent = texture->parentTexture()) {
		texture = parent;
	}
	return texture;
}

static void invokeHandlers(const std::vector<Indium::CommandBuffer::Handler>& handlers,
                           const std::shared_ptr<Indium::CommandBuffer>& buffer) noexcept {
	for (const auto& handler: handlers) {
		handler(buffer);
	}
}

Indium::CommandBuffer::~CommandBuffer() {};

static VkDebugUtilsLabelEXT debugLabel(const std::string& string) {
	VkDebugUtilsLabelEXT label {};
	label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
	label.pLabelName = string.c_str();
	return label;
}

std::shared_ptr<Indium::CommandQueue> Indium::PrivateCommandBuffer::commandQueue() {
	return _privateCommandQueue;
};
std::shared_ptr<Indium::Device> Indium::PrivateCommandBuffer::device() {
	return _privateDevice;
};

Indium::PrivateCommandBuffer::PrivateCommandBuffer(std::shared_ptr<PrivateCommandQueue> commandQueue):
	_privateCommandQueue(commandQueue)
{
	_privateDevice = _privateCommandQueue->privateDevice();

	_commandPool = _privateCommandQueue->acquireCommandPool();
	_commandBuffer = newSegment();
	if (auto* pool = _privateDevice->commandTimestampPool()) {
		_timestamps = pool->acquire();
		if (_timestamps) {
			_timestamps->recordStart(_commandBuffer);
		}
	}
};

VkCommandBuffer Indium::PrivateCommandBuffer::newSegment() {
	VkCommandBufferAllocateInfo allocInfo {};
	allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocInfo.commandPool = _commandPool;
	allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocInfo.commandBufferCount = 1;

	_privateDevice->noteCommandBufferBegun();

	VkCommandBuffer segment = VK_NULL_HANDLE;
	if (DynamicVK::vkAllocateCommandBuffers(_privateDevice->device(), &allocInfo, &segment) != VK_SUCCESS) {
		// TODO: handle this in a more C++-friendly way
		abort();
	}
	_allSegments.push_back(segment);

	VkCommandBufferBeginInfo beginInfo {};
	beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	if (DynamicVK::vkBeginCommandBuffer(segment, &beginInfo) != VK_SUCCESS) {
		// TODO: same
		abort();
	}
	if (!_debugGroups.empty() && debugLabelsEnabled() && DynamicVK::vkCmdBeginDebugUtilsLabelEXT) {
		for (const auto& group: _debugGroups) {
			auto label = debugLabel(group);
			DynamicVK::vkCmdBeginDebugUtilsLabelEXT(segment, &label);
		}
	}
	return segment;
};

VkResult Indium::PrivateCommandBuffer::endSegment(VkCommandBuffer segment) {
	// A logical group can span encoders and event submissions. Balance the labels in each segment.
	if (!_debugGroups.empty() && debugLabelsEnabled() && DynamicVK::vkCmdEndDebugUtilsLabelEXT) {
		for (size_t i = 0; i < _debugGroups.size(); ++i) {
			DynamicVK::vkCmdEndDebugUtilsLabelEXT(segment);
		}
	}
	return DynamicVK::vkEndCommandBuffer(segment);
}

void Indium::PrivateCommandBuffer::endUntrackedEncoder() {
	_hazards.fullBarrier(_commandBuffer);
};

void Indium::PrivateCommandBuffer::beginEncoderSegment(bool wantsPrologue) {
	// A texture kept equal to a buffer by copies around the encoders is outside what the tracker knows, and the
	// copies are recorded between the encoders, so with one every encoder ends with a barrier on everything.
	bool shadow = _privateDevice->hasBufferShadowTextures();
	_hazardsTracked = !shadow;
	if (!shadow && !wantsPrologue) {
		return;
	}
	if (shadow && _hazards.dirty()) {
		// what the encoders before this one left unordered must be before the copies that come next
		_hazards.fullBarrier(_commandBuffer);
	}
	// what was recorded so far ends here, so that copies for the encoder can go in front of its commands
	if (endSegment(_commandBuffer) != VK_SUCCESS) {
		// an unrecoverable failure, like the other command buffer calls that abort
		abort();
	}
	_finishedSegments.push_back(_commandBuffer);
	_commandBuffer = newSegment();
	_encoderSegmentOpen = true;
};

void Indium::PrivateCommandBuffer::noteTextureReference(const std::shared_ptr<Texture>& texture)
{
	if (!texture) {
		return;
	}
	std::scoped_lock lock(_mutex);
	recordTextureRoot(texture);
}

void Indium::PrivateCommandBuffer::recordTextureRoot(const std::shared_ptr<Texture>& texture)
{
	auto root = rootTexture(texture);
	_referencedTextureRoots.emplace(root);
	if (auto image = std::dynamic_pointer_cast<ConcreteTexture>(root); image && image->isVulkanPeerImage()) {
		_referencedPeerRoots.emplace(image);
	}
}

std::optional<std::vector<std::shared_ptr<Indium::Texture>>> Indium::PrivateCommandBuffer::copyReferencedTextureRoots()
{
	std::vector<std::shared_ptr<Texture>> roots;
	std::unordered_set<const Texture*> seen;
	std::scoped_lock lock(_mutex);
	roots.reserve(_referencedTextureRoots.size());
	seen.reserve(_referencedTextureRoots.size());
	for (const auto& reference: _referencedTextureRoots) {
		auto root = reference.lock();
		if (!root) {
			return std::nullopt;
		}
		if (seen.insert(root.get()).second) {
			roots.push_back(std::move(root));
		}
	}
	return roots;
}

void Indium::PrivateCommandBuffer::endEncoderSegment(const std::vector<std::shared_ptr<Texture>>& used, const std::vector<std::shared_ptr<Texture>>& written, const HazardTracker::Barriers& hazardBarriers) {
	if (!used.empty() || !written.empty()) {
		std::scoped_lock lock(_mutex);
		for (const auto* textures: { &used, &written }) {
			for (const auto& texture: *textures) {
				if (texture) {
					recordTextureRoot(texture);
				}
			}
		}
	}
	_encoderActive = false;

	// an encoder that began before the first such texture was made has no segment of its own and cannot have
	// copies recorded in front of it
	if (!_encoderSegmentOpen) {
		return;
	}
	_encoderSegmentOpen = false;

	const auto collect = [](const std::vector<std::shared_ptr<Texture>>& textures, std::vector<std::shared_ptr<PrivateTexture>>& out) {
		for (const auto& texture: textures) {
			auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
			if (!privateTexture || !privateTexture->isBufferShadow()) {
				continue;
			}
			auto privateRoot = std::dynamic_pointer_cast<PrivateTexture>(rootTexture(privateTexture));
			if (std::find(out.begin(), out.end(), privateRoot) == out.end()) {
				out.push_back(privateRoot);
			}
		}
	};
	std::vector<std::shared_ptr<PrivateTexture>> toRead;
	std::vector<std::shared_ptr<PrivateTexture>> toWrite;
	collect(used, toRead);
	collect(written, toRead);
	collect(written, toWrite);
	for (const auto& texture: toRead) {
		if (texture->mayBeWrittenByShader() && std::find(toWrite.begin(), toWrite.end(), texture) == toWrite.end()) {
			toWrite.push_back(texture);
		}
	}

	if (endSegment(_commandBuffer) != VK_SUCCESS) {
		// an unrecoverable failure, like the other command buffer calls that abort
		abort();
	}
	auto encoderSegment = _commandBuffer;

	if (!toRead.empty() || !hazardBarriers.empty()) {
		auto prologue = newSegment();
		HazardTracker::record(prologue, hazardBarriers);
		for (const auto& texture: toRead) {
			texture->recordBufferToImage(prologue);
		}
		endSegment(prologue);
		_finishedSegments.push_back(prologue);
	}
	_finishedSegments.push_back(encoderSegment);
	if (!toWrite.empty()) {
		auto epilogue = newSegment();
		for (const auto& texture: toWrite) {
			texture->recordImageToBuffer(epilogue);
		}
		endSegment(epilogue);
		_finishedSegments.push_back(epilogue);
	}

	// whatever is recorded between this encoder and the next
	_commandBuffer = newSegment();
};

Indium::PrivateCommandBuffer::~PrivateCommandBuffer() {
	if (!_committed) {
		// one that was enqueued must not hold the queue back
		_privateCommandQueue->abandon(this);
	}
	if (_commandPool != VK_NULL_HANDLE) {
		freeSegments(_commandPool, _allSegments);
	}
};

// The linear color attachments of a pass that renders to other attachments too, which the pass renders to optimally
// tiled copies of instead on a device that faults otherwise (PrivateDevice::rendersLinearAttachmentsThroughCopies()).
// A linear image that several samples are resolved into is replaced too, also in a pass without other attachments.
// Only a whole single-sample 2D texture is replaced: that is what a linear image can be.
static std::vector<Indium::PrivateRenderCommandEncoder::LinearAttachmentCopy> linearAttachmentCopies(
	const std::shared_ptr<Indium::PrivateDevice>& device, const Indium::RenderPassDescriptor& descriptor)
{
	std::vector<Indium::PrivateRenderCommandEncoder::LinearAttachmentCopy> copies;
	if (!device->rendersLinearAttachmentsThroughCopies()) {
		return copies;
	}
	size_t attachments = (descriptor.depthAttachment && descriptor.depthAttachment->texture) ||
		(descriptor.stencilAttachment && descriptor.stencilAttachment->texture) ? 1 : 0;
	for (const auto& color: descriptor.colorAttachments) {
		attachments += color.texture ? 1 : 0;
	}
	auto linear = [](std::shared_ptr<Indium::Texture> texture) {
		while (auto view = std::dynamic_pointer_cast<Indium::TextureView>(texture)) {
			texture = view->original();
		}
		auto concrete = std::dynamic_pointer_cast<Indium::ConcreteTexture>(texture);
		return concrete && concrete->hasLinearImage();
	};
	for (size_t index = 0; index < descriptor.colorAttachments.size(); ++index) {
		const auto& color = descriptor.colorAttachments[index];
		const bool resolve = !!color.resolveTexture;
		const auto& texture = resolve ? color.resolveTexture : color.texture;
		if (!color.texture || (!resolve && attachments < 2) || !linear(texture) || texture->textureType() != Indium::TextureType::e2D ||
			texture->sampleCount() != 1 || (resolve ? color.resolveLevel != 0 || color.resolveSlice != 0 || color.resolveDepthPlane != 0 :
			color.level != 0 || color.slice != 0 || color.depthPlane != 0)) {
			continue;
		}
		Indium::TextureDescriptor copyDescriptor = Indium::TextureDescriptor::texture2DDescriptor(texture->pixelFormat(),
			texture->width(), texture->height(), false);
		copyDescriptor.usage = Indium::TextureUsage::RenderTarget;
		copyDescriptor.resourceOptions = Indium::ResourceOptions::StorageModePrivate;
		auto copy = device->newTexture(copyDescriptor);
		if (copy) {
			copies.push_back({ index, texture, copy, resolve });
		}
	}
	return copies;
}

static void checkSamplePositions(const Indium::RenderPassDescriptor& descriptor) {
	if (descriptor.samplePositions.empty()) return;
	// A pass with a raster area is drawn at the standard positions.
	// An attachmentless request without a raster area cannot use custom positions.
	// Test: programmable-sample-positions.
	if ((descriptor.renderTargetWidth && descriptor.renderTargetHeight)
		|| (descriptor.depthAttachment && descriptor.depthAttachment->texture)
		|| (descriptor.stencilAttachment && descriptor.stencilAttachment->texture)
		|| std::any_of(descriptor.colorAttachments.begin(), descriptor.colorAttachments.end(),
			[](const auto& attachment) { return !!attachment.texture; })) {
		return;
	}
	throw std::runtime_error("programmable sample positions require VK_EXT_sample_locations, which this device does not support");
}

std::shared_ptr<Indium::RenderCommandEncoder> Indium::PrivateCommandBuffer::renderCommandEncoder(const RenderPassDescriptor& inDescriptor) {
	checkSamplePositions(inDescriptor);
	RenderPassDescriptor descriptor = inDescriptor;
	auto copies = linearAttachmentCopies(privateDevice(), descriptor);
	std::shared_ptr<BlitCommandEncoder> load;
	// The pass renders to an area of the size of its first color attachment. A larger texture keeps what is outside of it.
	std::shared_ptr<Texture> first;
	for (const auto& color: descriptor.colorAttachments) {
		if (color.texture) {
			first = color.texture;
			break;
		}
	}
	for (const auto& copy: copies) {
		auto& color = descriptor.colorAttachments[copy.index];
		const bool whole = first->width() >= copy.texture->width() && first->height() >= copy.texture->height();
		// What the pass would load from the texture. A color load action left Default is DontCare, which leaves the
		// contents of the texture itself in place: the copy starts with them too. A resolve loads nothing.
		if (!whole || (!copy.resolve && (color.loadAction == LoadAction::Load || color.loadAction == LoadAction::Default))) {
			if (!load) {
				load = blitCommandEncoder();
			}
			load->copy(copy.texture, 0, 0, Origin { 0, 0, 0 }, Size { copy.texture->width(), copy.texture->height(), 1 }, copy.copy, 0, 0, Origin { 0, 0, 0 });
		}
		(copy.resolve ? color.resolveTexture : color.texture) = copy.copy;
	}
	if (load) {
		load->endEncoding();
	}

	// the barriers for what the pass reads cannot be recorded once it has begun: they go in front of it
	beginEncoderSegment(true);
	std::shared_ptr<PrivateRenderCommandEncoder> encoder;
	try {
		encoder = std::make_shared<PrivateRenderCommandEncoder>(shared_from_this(), descriptor);
	} catch (...) {
		_encoderSegmentOpen = false;
		throw;
	}
	if (!copies.empty()) {
		encoder->setLinearAttachmentCopies(std::move(copies));
	}
	{
		std::scoped_lock lock(_mutex);
		_commandEncoders.push_back(encoder);
		_encoderSegmentPositions.push_back(_finishedSegments.size());
		_encoderActive = true;
	}
	return encoder;
};

std::shared_ptr<Indium::ParallelRenderCommandEncoder> Indium::PrivateCommandBuffer::parallelRenderCommandEncoder(const RenderPassDescriptor& descriptor) {
	checkSamplePositions(descriptor);
	auto encoder = std::make_shared<PrivateParallelRenderCommandEncoder>(shared_from_this(), descriptor);
	// The pass is recorded at the end, but the encoder is active immediately.
	_encoderActive = true;
	return encoder;
};

std::shared_ptr<Indium::BlitCommandEncoder> Indium::PrivateCommandBuffer::blitCommandEncoder() {
	beginEncoderSegment();
	auto encoder = std::make_shared<Indium::PrivateBlitCommandEncoder>(shared_from_this());
	{
		std::scoped_lock lock(_mutex);
		_commandEncoders.push_back(encoder);
		_encoderSegmentPositions.push_back(_finishedSegments.size());
		_encoderActive = true;
	}
	return encoder;
};

std::shared_ptr<Indium::BlitCommandEncoder> Indium::PrivateCommandBuffer::blitCommandEncoder(const BlitPassDescriptor& descriptor) {
	beginEncoderSegment();
	auto encoder = std::make_shared<Indium::PrivateBlitCommandEncoder>(shared_from_this(), descriptor);
	{
		std::scoped_lock lock(_mutex);
		_commandEncoders.push_back(encoder);
		_encoderSegmentPositions.push_back(_finishedSegments.size());
		_encoderActive = true;
	}
	return encoder;
};

std::shared_ptr<Indium::ComputeCommandEncoder> Indium::PrivateCommandBuffer::computeCommandEncoder() {
	return computeCommandEncoder(ComputePassDescriptor {});
};

std::shared_ptr<Indium::ComputeCommandEncoder> Indium::PrivateCommandBuffer::computeCommandEncoder(const ComputePassDescriptor& descriptor) {
	beginEncoderSegment();
	auto encoder = std::make_shared<Indium::PrivateComputeCommandEncoder>(shared_from_this(), descriptor);
	{
		std::scoped_lock lock(_mutex);
		_commandEncoders.push_back(encoder);
		_encoderSegmentPositions.push_back(_finishedSegments.size());
		_encoderActive = true;
	}
	return encoder;
};

std::shared_ptr<Indium::ComputeCommandEncoder> Indium::PrivateCommandBuffer::computeCommandEncoder(DispatchType dispatchType) {
	return computeCommandEncoder(ComputePassDescriptor { {}, dispatchType });
};

void Indium::PrivateCommandBuffer::encodeSignalEvent(const std::shared_ptr<Event>& event, uint64_t value) {
	addEventOperation(event, value, true);
};

void Indium::PrivateCommandBuffer::encodeWaitForEvent(const std::shared_ptr<Event>& event, uint64_t value) {
	addEventOperation(event, value, false);
};

void Indium::PrivateCommandBuffer::insertDebugSignpost(const std::string& string) {
	encoderInsertDebugSignpost(string);
}

void Indium::PrivateCommandBuffer::pushDebugGroup(const std::string& string) {
	if (!debugLabelsEnabled() || !_commandBuffer || !DynamicVK::vkCmdBeginDebugUtilsLabelEXT || !DynamicVK::vkCmdEndDebugUtilsLabelEXT) return;
	_debugGroups.push_back(string);
	auto label = debugLabel(_debugGroups.back());
	DynamicVK::vkCmdBeginDebugUtilsLabelEXT(_commandBuffer, &label);
}

void Indium::PrivateCommandBuffer::popDebugGroup() {
	if (_debugGroups.empty() || !debugLabelsEnabled() || !_commandBuffer) return;
	DynamicVK::vkCmdEndDebugUtilsLabelEXT(_commandBuffer);
	_debugGroups.pop_back();
}

void Indium::PrivateCommandBuffer::encoderInsertDebugSignpost(const std::string& string) {
	if (debugLabelsEnabled() && _commandBuffer != VK_NULL_HANDLE && DynamicVK::vkCmdInsertDebugUtilsLabelEXT) {
		auto label = debugLabel(string);
		DynamicVK::vkCmdInsertDebugUtilsLabelEXT(_commandBuffer, &label);
	}
}

void Indium::PrivateCommandBuffer::encoderPushDebugGroup(const std::string& string) {
	if (debugLabelsEnabled() && _commandBuffer != VK_NULL_HANDLE
		&& DynamicVK::vkCmdBeginDebugUtilsLabelEXT && DynamicVK::vkCmdEndDebugUtilsLabelEXT) {
		auto label = debugLabel(string);
		DynamicVK::vkCmdBeginDebugUtilsLabelEXT(_commandBuffer, &label);
		++_encoderDebugGroupDepth;
	}
}

void Indium::PrivateCommandBuffer::encoderPopDebugGroup() {
	if (_encoderDebugGroupDepth != 0 && debugLabelsEnabled() && _commandBuffer != VK_NULL_HANDLE
		&& DynamicVK::vkCmdEndDebugUtilsLabelEXT) {
		DynamicVK::vkCmdEndDebugUtilsLabelEXT(_commandBuffer);
		--_encoderDebugGroupDepth;
	}
}

void Indium::PrivateCommandBuffer::endEncoderDebugGroups() {
	if (!_commandBuffer || !debugLabelsEnabled()) return;
	while (_encoderDebugGroupDepth != 0) encoderPopDebugGroup();
}

void Indium::PrivateCommandBuffer::addEventOperation(const std::shared_ptr<Event>& event, uint64_t value, bool signal) {
	auto eventBase = std::dynamic_pointer_cast<PrivateEventBase>(event);
	if (!eventBase || eventBase->core()->device() != _privateDevice) {
		throw std::invalid_argument("The event does not belong to the command buffer's device");
	}

	std::scoped_lock lock(_mutex);
	if (_committed) {
		throw std::logic_error("The command buffer has been committed");
	}
	if (_encoderActive) {
		throw std::logic_error("An encoder is still active");
	}

	// the operation takes effect between the commands recorded so far and the ones recorded next, so they end up
	// in command buffers of their own
	if (endSegment(_commandBuffer) != VK_SUCCESS) {
		// an unrecoverable failure, like the other command buffer calls that abort
		abort();
	}
	_finishedSegments.push_back(_commandBuffer);
	_commandBuffer = newSegment();
	_eventOperations.push_back(EventOperation { eventBase->core(), value, signal, _finishedSegments.size() });
};

std::shared_ptr<Indium::ConcreteTexture> Indium::PrivateCommandBuffer::peerImage(const std::shared_ptr<Texture>& texture) const
{
	if (!texture) {
		return nullptr;
	}
	auto image = std::dynamic_pointer_cast<ConcreteTexture>(rootTexture(texture));
	return image && image->device() == _privateDevice && image->isVulkanPeerImage() ? image : nullptr;
}

bool Indium::PrivateCommandBuffer::waitForExternalTexture(const std::shared_ptr<Texture>& texture, int syncFd)
{
	std::scoped_lock lock(_mutex);
	auto image = peerImage(texture);
	if (_committed || !image || syncFd < -1 ||
		std::any_of(_externalAcquires.begin(), _externalAcquires.end(),
			[&](const auto& entry) { return entry.image == image; })) {
		return false;
	}

	auto semaphore = _privateDevice->getWrappedBinarySemaphore();
	int duplicate = syncFd < 0 ? -1 : fcntl(syncFd, F_DUPFD_CLOEXEC, 0);
	if (syncFd >= 0 && duplicate < 0) {
		return false;
	}
	if (!_privateDevice->importSemaphoreSyncFd(semaphore->semaphore, duplicate)) {
		if (duplicate >= 0) {
			close(duplicate);
		}
		return false;
	}
	_externalAcquires.push_back({ image, semaphore, {} });
	_retainedResources.push_back(std::move(image));
	_retainedSemaphores.push_back(std::move(semaphore));
	return true;
}

bool Indium::PrivateCommandBuffer::signalExternalTexture(const std::shared_ptr<Texture>& texture, ExternalTextureSignal signal)
{
	std::scoped_lock lock(_mutex);
	auto image = peerImage(texture);
	if (_committed || !image || !signal ||
		std::any_of(_externalReleases.begin(), _externalReleases.end(),
			[&](const auto& entry) { return entry.image == image; })) {
		return false;
	}

	auto semaphore = _privateDevice->getWrappedBinarySemaphore(SemaphoreExportKind::SyncFd);
	_externalReleases.push_back({ image, semaphore, std::move(signal) });
	_retainedResources.push_back(std::move(image));
	_retainedSemaphores.push_back(std::move(semaphore));
	return true;
}

std::optional<Indium::PrivateCommandBuffer::Error> Indium::PrivateCommandBuffer::error()
{
	std::scoped_lock lock(_mutex);
	return _error;
}

void Indium::PrivateCommandBuffer::recordError(Error error)
{
	if (!_error) {
		_error = error;
	}
}

bool Indium::PrivateCommandBuffer::cancel()
{
	{
		std::scoped_lock lock(_mutex);
		if (_committed || _encoderActive) {
			return false;
		}
		_committed = true;
		recordError({ Error::Code::Cancelled });
	}
	_privateCommandQueue->commit(shared_from_this());
	return true;
}

bool Indium::PrivateCommandBuffer::admitPeerTextures()
{
	using Use = PeerTextureAdmission::Use;
	if (_referencedPeerRoots.empty() && _externalAcquires.empty() && _externalReleases.empty()) {
		return true;
	}

	std::map<std::shared_ptr<ConcreteTexture>, Use, std::owner_less<>> uses;
	for (const auto& reference: _referencedPeerRoots) {
		auto image = reference.lock();
		if (!image) {
			recordError({ Error::Code::ExpiredPeerTexture });
			return false;
		}
		if (image->device() != _privateDevice) {
			recordError({ Error::Code::InvalidPeerTextureDevice });
			return false;
		}
		uses.try_emplace(std::move(image), Use::Local);
	}
	for (const auto& acquire: _externalAcquires) {
		uses.insert_or_assign(acquire.image, Use::Acquire);
	}
	for (const auto& release: _externalReleases) {
		auto [entry, inserted] = uses.try_emplace(release.image, Use::Release);
		if (!inserted) {
			entry->second = entry->second == Use::Acquire ? Use::AcquireAndRelease : Use::Release;
		}
	}

	_admittedPeerTextures.reserve(uses.size());
	for (const auto& [image, use]: uses) {
		if (!image->peerAdmission().admit(use)) {
			recordError({ Error::Code::PeerTextureBusy });
			rollbackPeerTextures();
			return false;
		}
		_admittedPeerTextures.emplace_back(image, use);
	}
	return true;
}

void Indium::PrivateCommandBuffer::rollbackPeerTextures()
{
	for (const auto& [image, use]: _admittedPeerTextures) {
		image->peerAdmission().rollback(use);
	}
	_admittedPeerTextures.clear();
}

void Indium::PrivateCommandBuffer::commit() {
	// buffers that stand in for the caller's memory take the bytes it holds now
	_privateDevice->syncShadowBuffers(true);

	{
		std::unique_lock lock(_mutex);

		if (_committed) {
			return;
		}
		_committed = true;

		if (admitPeerTextures()) {
			const auto result = finishRecording();
			if (result != VK_SUCCESS) {
				recordError({ Error::Code::EndRecording, result });
				rollbackPeerTextures();
			}
		}
	}

	// the queue's submission thread submits it once everything it waits for has happened and the command buffers
	// enqueued before it have been submitted
	_privateCommandQueue->commit(shared_from_this());
};

VkResult Indium::PrivateCommandBuffer::finishRecording() {
	// A view's precommit is its root's, and a texture's precommit records commands every time it is called, so each
	// root is precommitted once, at its first use.
	std::vector<std::shared_ptr<PrivateTexture>> precommitted;
	const auto precommit = [&](const std::vector<std::shared_ptr<Texture>>& textures) {
		for (const auto& texture: textures) {
			if (auto privateRoot = std::dynamic_pointer_cast<PrivateTexture>(rootTexture(texture))) {
				if (std::find(precommitted.begin(), precommitted.end(), privateRoot) == precommitted.end()) {
					precommitted.push_back(privateRoot);
					privateRoot->precommit(shared_from_this());
				}
			}
		}
	};

	for (const auto& encoder: _commandEncoders) {
		if (auto renderEncoder = std::dynamic_pointer_cast<PrivateRenderCommandEncoder>(encoder)) {
			precommit(renderEncoder->readOnlyTextures());
			precommit(renderEncoder->readWriteTextures());
		} else if (auto blitEncoder = std::dynamic_pointer_cast<PrivateBlitCommandEncoder>(encoder)) {
			precommit(blitEncoder->readOnlyTextures());
			precommit(blitEncoder->readWriteTextures());
		} else if (auto computeEncoder = std::dynamic_pointer_cast<PrivateComputeCommandEncoder>(encoder)) {
			// a drawable that a kernel wrote has the same work to do as one that was rendered to
			precommit(computeEncoder->usedTextures());
		}

		// TODO: same for other encoders
	}

	// The batches of a command buffer with event operations are separate queue submissions, which a queue need
	// not finish in order, but the command buffer is completed by the signal of the last one. The barrier
	// that ends it covers every earlier command of the queue, so that signal comes after theirs.
	if (!_eventOperations.empty()) {
		_hazards.fullBarrier(_commandBuffer);
	}

	endEncoderDebugGroups();
	if (_timestamps) {
		_timestamps->recordEnd(_commandBuffer);
	}
	return endSegment(_commandBuffer);
}

void Indium::PrivateCommandBuffer::enqueue() {
	{
		std::scoped_lock lock(_mutex);
		if (_committed) {
			return;
		}
	}
	_privateCommandQueue->enqueue(shared_from_this());
};

std::function<void()> Indium::PrivateCommandBuffer::beforeFinishSubmissionForTests;

void Indium::PrivateCommandBuffer::submitCompletionOnly()
{
	// Advance the queue timeline in order, even though no recorded commands, event signals
	// or waits, resource precommit work, or presentation are eligible for submission.
	VkSemaphoreSubmitInfo completion {};
	completion.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
	completion.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	_privateCommandQueue->nextCompletion(completion.semaphore, _completionValue);
	completion.value = _completionValue;
	VkSubmitInfo2 submit {};
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
	submit.signalSemaphoreInfoCount = 1;
	submit.pSignalSemaphoreInfos = &completion;
	auto result = DynamicVK::vkQueueSubmit2(_privateDevice->graphicsQueue(), 1, &submit, VK_NULL_HANDLE);
	if (result != VK_SUCCESS) {
		// on a lost device the queue completes it anyway (see PrivateDevice::deviceLost())
		_privateDevice->noteVulkanFailure(result, "vkQueueSubmit2");
		if (!_privateDevice->deviceLost()) {
			abort();
		}
		recordError({ Error::Code::DeviceLost, result });
	}
}

bool Indium::PrivateCommandBuffer::submitReady(std::vector<std::function<void()>>& afterSubmit) {
	std::unique_lock lock(_mutex);

	// Texture timeline values are handed out below and must reach the queue in the same order,
	// or a submission could wait on a binary semaphore that a later-reserved one signals first.
	std::unique_lock queueLock(_privateDevice->graphicsQueueMutex());

	if (_error) {
		submitCompletionOnly();
		afterSubmit.push_back([releases = std::move(_externalReleases)]() {
			for (const auto& release: releases) {
				release.signal(std::nullopt);
			}
		});
		return true;
	}

	if (!_submission) {
		prepareSubmission();
	}
	auto& submission = *_submission;

	// A queue submission that waits for an event value nothing has signaled yet holds up everything submitted
	// after it on the Vulkan queue, including the work that is to signal it from another command queue. So
	// a batch is only submitted once the values it waits for have been reached.
	size_t end = submission.next;
	for (; end < submission.batches.size(); ++end) {
		bool blocked = false;
		for (const auto& [core, value]: submission.batches[end].eventWaits) {
			if (core->reached(value)) {
				continue;
			}
			blocked = true;
			if (!submission.waiterRegistered) {
				submission.waiterRegistered = true;
				auto self = shared_from_this();
				_privateDevice->waitForSemaphore(core->semaphore(), value, [self, core = core]() {
					{
						std::scoped_lock waiterLock(self->_mutex);
						if (self->_submission) {
							self->_submission->waiterRegistered = false;
						}
					}
					self->_privateCommandQueue->wakeSubmission();
				});
			}
			break;
		}
		if (blocked) {
			break;
		}
	}

	if (end > submission.next) {
		// Host writes to textures (replaceRegion) made since the last submission are copied into their images
		// before this command buffer's work, so that it sees them.
		_privateDevice->textureUploader().flushLocked();

		std::vector<VkSubmitInfo2> infos;
		infos.reserve(end - submission.next);
		for (size_t i = submission.next; i < end; ++i) {
			auto& batch = submission.batches[i];

			// Acquire per-texture timeline semaphores right when this batch is submitted, so a batch
			// waiting on an event never holds or delays texture semaphores across event boundaries.
			const auto handleTextureSemaphores = [&](const std::shared_ptr<PrivateTexture>& privateTexture) {
				uint64_t waitValue;
				std::shared_ptr<BinarySemaphore> extraWaitSema;
				uint64_t signalValue;
				const auto& sema = privateTexture->acquire(waitValue, extraWaitSema, signalValue);

				if (extraWaitSema) {
					_retainedSemaphores.push_back(extraWaitSema);
					VkSemaphoreSubmitInfo extraWaitInfo {};
					extraWaitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
					extraWaitInfo.semaphore = extraWaitSema->semaphore;
					extraWaitInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
					batch.waits.push_back(extraWaitInfo);
				}

				VkSemaphoreSubmitInfo waitInfo {};
				waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
				waitInfo.semaphore = sema.semaphore;
				waitInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				waitInfo.value = waitValue;
				batch.waits.push_back(waitInfo);

				if (signalValue != 0) {
					VkSemaphoreSubmitInfo signalInfo {};
					signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
					signalInfo.semaphore = sema.semaphore;
					signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
					signalInfo.value = signalValue;
					batch.signals.push_back(signalInfo);
				}
			};

			for (const auto& texture: batch.readOnlyTextures) {
				handleTextureSemaphores(std::dynamic_pointer_cast<PrivateTexture>(texture));
			}
			for (const auto& texture: batch.readWriteTextures) {
				handleTextureSemaphores(std::dynamic_pointer_cast<PrivateTexture>(texture));
			}
			for (const auto& texture: batch.presentableWrites) {
				auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
				auto sema = _privateDevice->getWrappedBinarySemaphore(privateTexture->presentationSemaphoreExport());
				privateTexture->beginUpdatingPresentationSemaphore(sema);
				VkSemaphoreSubmitInfo signalInfo {};
				signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
				signalInfo.semaphore = sema->semaphore;
				signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				batch.signals.push_back(signalInfo);
				_retainedSemaphores.push_back(sema);
				submission.readWriteTextures.push_back(texture);
				submission.presentationSemaphores.push_back(std::move(sema));
			}

			// A signal that does not raise the value (another command buffer or the host got there first) is
			// dropped; the order of the submissions decides.
			for (const auto& [core, value]: batch.eventSignals) {
				if (core->reserveDeviceSignal(value)) {
					VkSemaphoreSubmitInfo signalInfo {};
					signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
					signalInfo.semaphore = core->semaphore();
					signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
					signalInfo.value = value;
					batch.signals.push_back(signalInfo);
				}
			}

			if (i + 1 == submission.batches.size()) {
				// Assigning _completionValue when the last batch is submitted is safe because
				// PrivateCommandQueue::drain() submits one command buffer at a time in FIFO order and
				// holds back later command buffers until submitReady() returns true; nothing reads
				// completionValue() (or releases waitUntilScheduled()) until after submitReady() returns true.
				VkSemaphoreSubmitInfo completionInfo {};
				completionInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
				completionInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				_privateCommandQueue->nextCompletion(completionInfo.semaphore, _completionValue);
				completionInfo.value = _completionValue;
				batch.signals.push_back(completionInfo);
			}

			VkSubmitInfo2 info {};
			info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
			info.commandBufferInfoCount = batch.commandBuffers.size();
			info.pCommandBufferInfos = batch.commandBuffers.data();
			info.signalSemaphoreInfoCount = batch.signals.size();
			info.pSignalSemaphoreInfos = batch.signals.data();
			info.waitSemaphoreInfoCount = batch.waits.size();
			info.pWaitSemaphoreInfos = batch.waits.data();
			infos.push_back(info);
		}

		// FIXME: we need to check if the queue we're submitting on supports the operations encoded in the command buffer.
		//        the Device constructor tries to choose command queues that support as many operations as possible, but it's possible
		//        that a particular device only supports certain operations on certain queues (e.g. maybe it only supports transfer operations
		//        on an exclusive queue that doesn't support graphics or compute).
		auto result = DynamicVK::vkQueueSubmit2(_privateDevice->graphicsQueue(), infos.size(), infos.data(), VK_NULL_HANDLE);
		if (result != VK_SUCCESS) {
			// on a lost device the queue completes the command buffer anyway (see PrivateDevice::deviceLost())
			_privateDevice->noteVulkanFailure(result, "vkQueueSubmit2");
			if (!_privateDevice->deviceLost()) {
				// any other failure has no way to be reported
				abort();
			}
			recordError({ Error::Code::DeviceLost, result });
		}
		_submittedWork = true;
		submission.next = end;
	}

	if (submission.next < submission.batches.size()) {
		return false;
	}

	auto self = shared_from_this();
	auto readWriteTextures = std::move(submission.readWriteTextures);
	auto presentationSemaphores = std::move(submission.presentationSemaphores);
	// What this command buffer presents is taken here, while the mutex is held, and not when the submission is finished
	// below: retire() clears _drawablesToPresent, and the drawables have to survive until they have been presented.
	auto drawablesToPresent = _drawablesToPresent;
	auto externalReleases = std::move(_externalReleases);
	_submission.reset();

	queueLock.unlock();
	lock.unlock();

	afterSubmit.push_back([self, readWriteTextures = std::move(readWriteTextures), presentationSemaphores = std::move(presentationSemaphores), drawablesToPresent = std::move(drawablesToPresent),
		externalReleases = std::move(externalReleases)]() {
		if (beforeFinishSubmissionForTests) {
			beforeFinishSubmissionForTests();
		}
		self->finishSubmission(readWriteTextures, presentationSemaphores, drawablesToPresent);
		std::vector<std::optional<int>> descriptors;
		descriptors.reserve(externalReleases.size());
		for (const auto& release: externalReleases) {
			int descriptor = -1;
			const bool exported = self->_privateDevice->exportSemaphoreSyncFd(release.semaphore->semaphore, descriptor);
			if (!exported) {
				std::scoped_lock lock(self->_mutex);
				self->recordError({ Error::Code::ExportPeerSignal });
			}
			release.image->peerAdmission().publishRelease(exported);
			descriptors.push_back(exported ? std::optional<int>(descriptor) : std::nullopt);
		}
		for (size_t i = 0; i < externalReleases.size(); ++i) {
			externalReleases[i].signal(descriptors[i]);
		}
	});
	return true;
};

void Indium::PrivateCommandBuffer::prepareSubmission() {
	auto submissionPtr = std::make_unique<Submission>();
	auto& submission = *submissionPtr;

	// One batch per stretch between event operations. A signal ends its batch, so that nothing recorded after it
	// delays it; a wait starts one, so that it only holds back what is recorded after it.
	std::vector<VkCommandBuffer> segments = _finishedSegments;
	segments.push_back(_commandBuffer);

	auto& batches = submission.batches;
	batches.emplace_back();
	std::vector<size_t> segmentToBatch(segments.size(), 0);
	size_t nextOperation = 0;
	for (size_t i = 0; i < segments.size(); ++i) {
		for (; nextOperation < _eventOperations.size() && _eventOperations[nextOperation].position <= i; ++nextOperation) {
			const auto& operation = _eventOperations[nextOperation];

			if (operation.signal) {
				// whether it is submitted is decided when its batch is
				batches.back().eventSignals.emplace_back(operation.core, operation.value);
				batches.back().closed = true;
			} else {
				if (batches.back().closed || !batches.back().commandBuffers.empty() || !batches.back().signals.empty() || !batches.back().eventSignals.empty()) {
					batches.emplace_back();
				}
				VkSemaphoreSubmitInfo info {};
				info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
				info.semaphore = operation.core->semaphore();
				info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				info.value = operation.value;
				batches.back().waits.push_back(info);
				batches.back().eventWaits.emplace_back(operation.core, operation.value);
			}
		}

		if (batches.back().closed) {
			batches.emplace_back();
		}
		segmentToBatch[i] = batches.size() - 1;
		batches.back().commandBuffers.push_back(VkCommandBufferSubmitInfo { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, segments[i], 0 });
	}

	// Partition each encoder's textures into the batch that executes it. Texture semaphores are
	// acquired per batch when submitReady() actually submits that batch.
	assert(_encoderSegmentPositions.size() == _commandEncoders.size());
	for (size_t k = 0; k < _commandEncoders.size(); ++k) {
		const auto& encoder = _commandEncoders[k];
		const size_t segPos = _encoderSegmentPositions[k];
		assert(segPos < segmentToBatch.size());
		auto& batch = batches[segmentToBatch[segPos]];
		auto& readOnlyTextures = batch.readOnlyTextures;
		auto& readWriteTextures = batch.readWriteTextures;

		if (auto renderEncoder = std::dynamic_pointer_cast<PrivateRenderCommandEncoder>(encoder)) {
			for (const auto& tex : renderEncoder->readOnlyTextures()) {
				if (std::find(readOnlyTextures.begin(), readOnlyTextures.end(), tex) == readOnlyTextures.end()) {
					readOnlyTextures.push_back(tex);
				}
			}
			for (const auto& tex : renderEncoder->readWriteTextures()) {
				if (std::find(readWriteTextures.begin(), readWriteTextures.end(), tex) == readWriteTextures.end()) {
					readWriteTextures.push_back(tex);
				}
			}
		} else if (auto blitEncoder = std::dynamic_pointer_cast<PrivateBlitCommandEncoder>(encoder)) {
			for (const auto& tex : blitEncoder->readOnlyTextures()) {
				if (std::find(readOnlyTextures.begin(), readOnlyTextures.end(), tex) == readOnlyTextures.end()) {
					readOnlyTextures.push_back(tex);
				}
			}
			for (const auto& tex : blitEncoder->readWriteTextures()) {
				if (std::find(readWriteTextures.begin(), readWriteTextures.end(), tex) == readWriteTextures.end()) {
					readWriteTextures.push_back(tex);
				}
			}
		} else if (auto computeEncoder = std::dynamic_pointer_cast<PrivateComputeCommandEncoder>(encoder)) {
			// a kernel can write the textures it was given if they were made with ShaderWrite usage
			for (const auto& tex : computeEncoder->usedTextures()) {
				auto& textures = (tex->usage() & TextureUsage::ShaderWrite) != TextureUsage::Unknown ? readWriteTextures : readOnlyTextures;
				if (std::find(textures.begin(), textures.end(), tex) == textures.end()) {
					textures.push_back(tex);
				}
			}
		}

		// TODO: implement this for other encoders (we need to synchronize those texture accesses as well)
	}

	// A view shares its synchronization state with the texture it was made from, so acquiring a
	// texture and a view of it separately would make this submission wait for its own signal.
	// Synchronize each underlying texture once per batch, and only as written if any use in the batch writes.
	const auto toRoots = [&](std::vector<std::shared_ptr<Texture>>& textures) {
		std::vector<std::shared_ptr<Texture>> roots;
		for (const auto& texture: textures) {
			auto root = rootTexture(texture);
			if (std::find(roots.begin(), roots.end(), root) == roots.end()) {
				roots.push_back(root);
			}
		}
		textures = std::move(roots);
	};

	std::map<std::shared_ptr<Texture>, size_t> lastPresentableBatch;
	for (size_t b = 0; b < batches.size(); ++b) {
		auto& batch = batches[b];
		toRoots(batch.readWriteTextures);
		toRoots(batch.readOnlyTextures);
		batch.readOnlyTextures.erase(std::remove_if(batch.readOnlyTextures.begin(), batch.readOnlyTextures.end(), [&](const auto& texture) {
			return std::find(batch.readWriteTextures.begin(), batch.readWriteTextures.end(), texture) != batch.readWriteTextures.end();
		}), batch.readOnlyTextures.end());

		for (const auto& texture: batch.readWriteTextures) {
			auto privateTexture = std::dynamic_pointer_cast<PrivateTexture>(texture);
			if (privateTexture && privateTexture->isPresentable()) {
				lastPresentableBatch[texture] = b;
			}
		}
	}
	for (const auto& [texture, batchIdx]: lastPresentableBatch) {
		batches[batchIdx].presentableWrites.push_back(texture);
	}

	appendExternalTransfers(submission);

	_submission = std::move(submissionPtr);
};

void Indium::PrivateCommandBuffer::appendExternalTransfers(Submission& submission)
{
	if (_externalAcquires.empty() && _externalReleases.empty()) {
		return;
	}

	constexpr ExternalImageOwnership ownership { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
	constexpr auto stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	constexpr auto access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
	const auto family = *_privateDevice->graphicsQueueFamilyIndex();
	const auto record = [&](const std::vector<ExternalTextureTransfer>& transfers,
	                        std::vector<VkSemaphoreSubmitInfo>& signals, bool release) {
		const auto segment = newSegment();
		std::vector<VkImageMemoryBarrier2> barriers;
		barriers.reserve(transfers.size());
		for (const auto& transfer: transfers) {
			const auto image = transfer.image->image();
			barriers.push_back(release ? ownership.release(image, family, stage, access) :
				ownership.acquire(image, family, stage, access));
			VkSemaphoreSubmitInfo signal {};
			signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
			signal.semaphore = transfer.semaphore->semaphore;
			signal.stageMask = stage;
			signals.push_back(signal);
		}
		VkDependencyInfo dependency {};
		dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
		dependency.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
		dependency.pImageMemoryBarriers = barriers.data();
		DynamicVK::vkCmdPipelineBarrier2(segment, &dependency);
		if (endSegment(segment) != VK_SUCCESS) {
			abort();
		}
		return VkCommandBufferSubmitInfo { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, segment, 0 };
	};

	if (!_externalAcquires.empty()) {
		auto& batch = submission.batches.front();
		const auto acquire = record(_externalAcquires, batch.waits, false);
		batch.commandBuffers.insert(batch.commandBuffers.begin(), acquire);
		_externalAcquires.clear();
	}
	if (!_externalReleases.empty()) {
		auto& batch = submission.batches.back();
		batch.commandBuffers.push_back(record(_externalReleases, batch.signals, true));
	}
}

void Indium::PrivateCommandBuffer::finishSubmission(const std::vector<std::shared_ptr<Texture>>& readWriteTextures, const std::vector<std::shared_ptr<BinarySemaphore>>& presentationSemaphores, const std::vector<std::shared_ptr<Drawable>>& drawablesToPresent) {
	// now that the binary semaphore signals are pending, we can allow them to be used
	for (size_t i = 0; i < readWriteTextures.size(); ++i) {
		if (presentationSemaphores[i]) {
			std::dynamic_pointer_cast<PrivateTexture>(readWriteTextures[i])->endUpdatingPresentationSemaphore();
		}
	}

	// we can now queue drawables for presentation and they'll be synchronized properly
	for (const auto& drawable: drawablesToPresent) {
		drawable->present();
	}
};

void Indium::PrivateCommandBuffer::recordDeviceLoss() {
	std::scoped_lock lock(_mutex);
	recordError({ Error::Code::DeviceLost, VK_ERROR_DEVICE_LOST });
};

void Indium::PrivateCommandBuffer::markCompleted() {
	std::vector<std::shared_ptr<PrivateBuffer>> invalidated;
	std::shared_ptr<CommandTimestamps> timestamps;
	bool submittedWork;
	{
		std::unique_lock lock(_mutex);
		submittedWork = _submittedWork;
		invalidated.swap(_hostInvalidatedBuffers);
		timestamps = _timestamps;
	}
	if (submittedWork) {
		if (timestamps) {
			timestamps->resolve();
		}
		// the caller's memory gets what the GPU wrote before anything learns that the command buffer is done
		_privateDevice->syncShadowBuffers(false);
		for (const auto& buffer: invalidated) {
			buffer->invalidateMappedRange();
		}
	}
	{
		std::unique_lock lock(_mutex);
		for (const auto& [image, use]: _admittedPeerTextures) {
			if (use == PeerTextureAdmission::Use::Local || use == PeerTextureAdmission::Use::Acquire) {
				image->peerAdmission().complete(use);
			}
		}
		_completed = true;
	}
	_completedCondvar.notify_all();
};

void Indium::PrivateCommandBuffer::runScheduledHandlers() {
	auto self = shared_from_this();

	std::vector<Handler> scheduledHandlers;
	{
		std::unique_lock lock(_mutex);
		scheduledHandlers.swap(_scheduledHandlers);
	}
	invokeHandlers(scheduledHandlers, self);

	{
		std::unique_lock lock(_mutex);
		_scheduledHandlersFinished = true;
	}
	_scheduledCondvar.notify_all();
};

bool Indium::PrivateCommandBuffer::retirable() {
	std::unique_lock lock(_mutex);
	return _completed && _scheduledHandlersFinished;
};

void Indium::PrivateCommandBuffer::retire() {
	auto self = shared_from_this();

	std::vector<Handler> completedHandlers;
	{
		std::unique_lock lock(_mutex);
		completedHandlers.swap(_completedHandlers);
	}
	invokeHandlers(completedHandlers, self);

	// The GPU is done with everything the command buffer recorded: release what it held for the GPU's sake, though
	// the client may keep the command buffer itself for as long as it likes.
	std::vector<std::shared_ptr<CommandEncoder>> encoders;
	std::vector<std::shared_ptr<Drawable>> drawables;
	std::vector<EventOperation> eventOperations;
	std::vector<VkCommandBuffer> segments;
	std::vector<std::shared_ptr<BinarySemaphore>> semaphores;
	std::vector<std::shared_ptr<Resource>> resources;
	std::vector<std::shared_ptr<PipelineTimer>> timers;
	decltype(_admittedPeerTextures) admitted;
	decltype(_externalAcquires) acquires;
	bool submittedWork;
	VkCommandPool pool = VK_NULL_HANDLE;
	{
		std::unique_lock lock(_mutex);
		submittedWork = _submittedWork;
		timers.swap(_pipelineTimers);
		semaphores.swap(_retainedSemaphores);
		resources.swap(_retainedResources);
		admitted.swap(_admittedPeerTextures);
		acquires.swap(_externalAcquires);
		_referencedTextureRoots.clear();
		_referencedPeerRoots.clear();
		encoders.swap(_commandEncoders);
		_encoderSegmentPositions.clear();
		drawables.swap(_drawablesToPresent);
		eventOperations.swap(_eventOperations);
		segments.swap(_allSegments);
		_finishedSegments.clear();
		_commandBuffer = VK_NULL_HANDLE;
		std::swap(pool, _commandPool);
	}
	if (pool != VK_NULL_HANDLE) {
		freeSegments(pool, segments);
	}
	// the GPU is done, so the timestamps are there
	if (submittedWork) {
		for (auto& timer: timers) {
			timer->resolve();
		}
	}
	timers.clear();
	// what these held may have been the last reference to the device: nothing is locked here
	encoders.clear();
	drawables.clear();
	eventOperations.clear();
	semaphores.clear();
	resources.clear();
	admitted.clear();
	acquires.clear();

	{
		std::unique_lock lock(_mutex);
		_completedHandlersFinished = true;
	}
	_completedCondvar.notify_all();
};

void Indium::PrivateCommandBuffer::freeSegments(VkCommandPool pool, const std::vector<VkCommandBuffer>& segments) {
	for (auto segment: segments) {
		DynamicVK::vkFreeCommandBuffers(_privateDevice->device(), pool, 1, &segment);
	}
	_privateCommandQueue->releaseCommandPool(pool);
};

void Indium::PrivateCommandBuffer::presentDrawable(std::shared_ptr<Drawable> drawable) {
	std::scoped_lock lock(_mutex);
	if (_committed) {
		// TODO
		abort();
	}
	_drawablesToPresent.push_back(drawable);
};

void Indium::PrivateCommandBuffer::addScheduledHandlerLocked(std::function<void(std::shared_ptr<CommandBuffer>)> handler) {
	_scheduledHandlers.push_back(handler);
};

void Indium::PrivateCommandBuffer::addCompletedHandlerLocked(std::function<void(std::shared_ptr<CommandBuffer>)> handler) {
	_completedHandlers.push_back(handler);
};

void Indium::PrivateCommandBuffer::addScheduledHandler(std::function<void(std::shared_ptr<CommandBuffer>)> handler) {
	std::scoped_lock lock(_mutex);
	if (_committed) {
		// TODO
		abort();
	}
	addScheduledHandlerLocked(handler);
};

void Indium::PrivateCommandBuffer::addCompletedHandler(std::function<void(std::shared_ptr<CommandBuffer>)> handler) {
	std::scoped_lock lock(_mutex);
	if (_committed) {
		// TODO
		abort();
	}
	addCompletedHandlerLocked(handler);
};

void Indium::PrivateCommandBuffer::waitUntilCompleted() {
	std::unique_lock lock(_mutex);

	if (std::this_thread::get_id() != _privateCommandQueue->handlerThreadId()) {
		while (!_completedHandlersFinished) {
			_completedCondvar.wait(lock);
		}
		return;
	}

	while (!_completed) {
		_completedCondvar.wait(lock);
	}
	// While a scheduled handler of an earlier command buffer is on the stack, FIFO completion
	// order forbids retiring a later command buffer ahead of it.
	if (!_completedHandlersFinished && !_privateCommandQueue->inScheduledHandler()) {
		lock.unlock();
		_privateCommandQueue->runHandlers();
	}
};

void Indium::PrivateCommandBuffer::waitUntilScheduled() {
	std::unique_lock lock(_mutex);
	while (!_scheduledHandlersFinished) {
		_scheduledCondvar.wait(lock);
	}
};

bool Indium::PrivateCommandBuffer::gpuTimeRange(uint64_t* startNanoseconds, uint64_t* endNanoseconds) const
{
	return _timestamps && _timestamps->timeRange(startNanoseconds, endNanoseconds);
}

bool Indium::CommandBuffer::gpuTimeRange(uint64_t* startNanoseconds, uint64_t* endNanoseconds) const
{
	auto buffer = dynamic_cast<const PrivateCommandBuffer*>(this);
	return buffer && buffer->gpuTimeRange(startNanoseconds, endNanoseconds);
}
