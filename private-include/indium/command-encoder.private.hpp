#pragma once

#include <algorithm>
#include <stdexcept>
#include <vector>
#include <memory>
#include <optional>
#include <array>
#include <forward_list>
#include <functional>
#include <map>
#include <cstdint>
#include <cstring>

#include <indium/command-encoder.hpp>
#include <indium/device.private.hpp>
#include <indium/buffer.hpp>
#include <indium/sampler.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/texture.private.hpp>
#include <indium/library.private.hpp>
#include <indium/argument-encoder.private.hpp>
#include <indium/descriptor-set-recycler.private.hpp>
#include <indium/dynamic-vk.hpp>

namespace Indium {
	/**
	 * Whether `size` bytes of indirect arguments at `offset` can be read from `buffer`: a Vulkan indirect
	 * command may only read inside the buffer, from an offset that is a multiple of 4 (which is also the
	 * alignment Metal asks for). An indirect command that fails this is not recorded.
	 */
	inline bool indirectArgumentsFit(const std::shared_ptr<Buffer>& buffer, size_t offset, size_t size) {
		return buffer && offset % 4 == 0 && offset <= buffer->length() && size <= buffer->length() - offset;
	}

	/**
	 * Bump allocation of small, short-lived GPU data (setBytes constants and the per-draw buffer
	 * address tables) from shared 256 KiB chunks, instead of one buffer, and so one device memory
	 * allocation, per draw or dispatch. Every chunk goes into the encoder's keep-alive list, so it
	 * lives until the command buffer has completed; allocations never overlap, so data written for
	 * one draw is never overwritten by a later one.
	 *
	 * The address tables have chunks of their own, in memory that holds nothing else (see MemoryPool::Kind).
	 */
	struct ScratchArena {
		static constexpr size_t chunkSize = 256 * 1024;
		// at least Vulkan's largest permitted minUniformBufferOffsetAlignment, so an allocation can
		// be the offset of a uniform buffer descriptor
		static constexpr size_t alignment = 256;
		// larger requests get a buffer of their own
		static constexpr size_t maxScratchAllocation = chunkSize / 8;

		struct Chunk {
			std::shared_ptr<Buffer> buffer;
			size_t used = 0;
		};
		Chunk constants;
		Chunk addressTables;

		// the resources of the argument buffers the draws and dispatches used, which stay alive with the encoder
		ArgumentRetention arguments;

		std::pair<std::shared_ptr<Buffer>, size_t> allocateConstants(const std::shared_ptr<Device>& device, const void* bytes, size_t length, std::vector<std::shared_ptr<Buffer>>& keepAlive) {
			return allocate(constants, [&](size_t size) {
				return device->newBuffer(size, ResourceOptions::StorageModeShared);
			}, bytes, length, keepAlive);
		};

		std::pair<std::shared_ptr<Buffer>, size_t> allocateAddressTable(const std::shared_ptr<PrivateDevice>& device, const void* bytes, size_t length, std::vector<std::shared_ptr<Buffer>>& keepAlive) {
			return allocate(addressTables, [&](size_t size) -> std::shared_ptr<Buffer> {
				return std::make_shared<PrivateBuffer>(device, size, ResourceOptions::StorageModeShared, PrivateBuffer::Contents::Zeroed, MemoryPool::Kind::BufferAddresses);
			}, bytes, length, keepAlive);
		};

	private:
		template<typename NewBuffer>
		static std::pair<std::shared_ptr<Buffer>, size_t> allocate(Chunk& chunk, NewBuffer newBuffer, const void* bytes, size_t length, std::vector<std::shared_ptr<Buffer>>& keepAlive) {
			if (length > maxScratchAllocation) {
				auto buffer = newBuffer(length);
				keepAlive.push_back(buffer);
				std::memcpy(buffer->contents(), bytes, length);
				return { buffer, 0 };
			}

			size_t offset = (chunk.used + alignment - 1) & ~(alignment - 1);
			if (!chunk.buffer || offset + length > chunkSize) {
				chunk.buffer = newBuffer(chunkSize);
				keepAlive.push_back(chunk.buffer);
				offset = 0;
			}

			std::memcpy(static_cast<char*>(chunk.buffer->contents()) + offset, bytes, length);
			chunk.used = offset + length;
			return { chunk.buffer, offset };
		};
	};

	/** A number no earlier call returned; never 0. */
	uint64_t nextFunctionResourcesRevision();

	/** Whether two pointers keep the same object alive (an aliasing pointer to the same address does not count). */
	template<typename T>
	bool sameReference(const std::shared_ptr<T>& a, const std::shared_ptr<T>& b) {
		return a.get() == b.get() && !a.owner_before(b) && !b.owner_before(a);
	}

	struct FunctionResources {
		// Names the set of resources referenced below. Every mutator that changes which resources are
		// referenced gives it a value no earlier state had, and so does constructing a new object (an
		// encoder that resets its bindings with `= {}`). Copies with the same revision reference the same
		// resources, which is all SavedFunctionResources needs to know. A change of a buffer's offset does
		// not change the references and leaves it alone. Code that writes the members directly has to set it.
		uint64_t revision = nextFunctionResourcesRevision();
		std::vector<std::pair<std::shared_ptr<Buffer>, size_t>> buffers;
		std::vector<std::shared_ptr<Texture>> textures;
		// every texture that was ever set, including the ones a later call replaced (the draws and dispatches
		// in between used them)
		std::vector<std::shared_ptr<Texture>> usedTextures;
		std::vector<std::shared_ptr<SamplerState>> samplers;

		void setBytes(const std::shared_ptr<Device>& device, ScratchArena& scratch, std::vector<std::shared_ptr<Buffer>>& keepAlive, const void* bytes, size_t length, size_t index) {
			// Metal copies the bytes at the time of the call
			auto allocation = scratch.allocateConstants(device, bytes, length, keepAlive);

			if (buffers.size() <= index) {
				buffers.resize(index + 1);
			}

			// the next constants usually come from the same chunk of the arena
			if (!sameReference(buffers[index].first, allocation.first)) {
				revision = nextFunctionResourcesRevision();
			}
			buffers[index] = std::move(allocation);
		};

		void setBuffer(std::shared_ptr<Buffer> buffer, size_t offset, size_t index) {
			if (buffers.size() <= index) {
				buffers.resize(index + 1);
			}

			if (!sameReference(buffers[index].first, buffer)) {
				revision = nextFunctionResourcesRevision();
			}
			buffers[index] = std::make_pair(buffer, offset);
		};

		void setBufferOffset(size_t offset, size_t index) {
			// only meaningful for a buffer that is already bound
			if (index < buffers.size()) {
				buffers[index].second = offset;
			}
		};

		void setSamplerState(std::shared_ptr<SamplerState> state, std::optional<std::pair<float, float>> lodClamps, size_t index) {
			if (samplers.size() <= index) {
				samplers.resize(index + 1);
			}

			if (lodClamps) {
				auto privateState = std::dynamic_pointer_cast<PrivateSamplerState>(state);
				samplers[index] = privateState->cloneWithClamps(lodClamps->first, lodClamps->second);
				// a clone is a new object
				revision = nextFunctionResourcesRevision();
			} else {
				if (!sameReference(samplers[index], state)) {
					revision = nextFunctionResourcesRevision();
				}
				samplers[index] = state;
			}
		};

		void setTexture(std::shared_ptr<Texture> texture, size_t index) {
			if (textures.size() <= index) {
				textures.resize(index + 1);
			}

			if (!sameReference(textures[index], texture)) {
				revision = nextFunctionResourcesRevision();
			}
			textures[index] = texture;
			if (texture && std::find(usedTextures.begin(), usedTextures.end(), texture) == usedTextures.end()) {
				usedTextures.push_back(texture);
			}
		};
	};

	/**
	 * Keeps the resources that the draws or dispatches of an encoder were made with alive until the encoder
	 * is gone, which is after its command buffer has completed. A draw that finds the bindings as the draw
	 * before left them has nothing new to keep, so only a state with a different revision is copied.
	 */
	class SavedFunctionResources {
	public:
		/** Returns whether `current` was copied. */
		bool save(const FunctionResources& current) {
			if (_lastRevision == current.revision) {
				return false;
			}
			_snapshots.push_back(current);
			_lastRevision = current.revision;
			return true;
		};

		size_t snapshotCount() const {
			return _snapshots.size();
		};

	private:
		std::vector<FunctionResources> _snapshots;
		uint64_t _lastRevision = 0;
	};

	/** The access a function makes to a texture it uses as `type`. */
	inline VkAccessFlags2 textureAccessFlags(TextureAccessType type) {
		switch (type) {
			case TextureAccessType::Write:
				return VK_ACCESS_2_SHADER_WRITE_BIT;
			case TextureAccessType::ReadWrite:
				return VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
			default:
				return VK_ACCESS_2_SHADER_READ_BIT;
		}
	}

	/**
	 * What an ArgumentEncoder recorded for, or the app wrote to, the argument buffer that is bound at its index, or
	 * nullptr when the buffer bound there (or its offset) was never encoded into and holds nothing.
	 */
	inline std::shared_ptr<ArgumentTable> argumentTableOf(const FunctionResources& resources, const ArgumentBufferInfo& argumentBuffer) {
		if (argumentBuffer.index >= resources.buffers.size()) {
			return nullptr;
		}
		auto buffer = std::dynamic_pointer_cast<PrivateBuffer>(resources.buffers[argumentBuffer.index].first);
		return buffer ? syncedArgumentTable(*buffer, resources.buffers[argumentBuffer.index].second, argumentBuffer) : nullptr;
	}

	/**
	 * Tells `fn(range, access)` about every tracked resource the function can reach through the bindings it was
	 * compiled with, with the access it may make: a texture as its binding says, a buffer as read and written
	 * (the binding does not say whether the function writes through it). Returns whether it can also reach a
	 * resource that is not tracked, which the caller orders itself, if the encoder says anything about it.
	 */
	template<typename Fn>
	bool forEachBoundResource(const FunctionResources& resources, const FunctionInfo& info, Fn&& fn) {
		bool untracked = false;
		for (const auto& binding: info.bindings) {
			if (binding.type == BindingType::Buffer) {
				if (binding.index >= resources.buffers.size()) {
					continue;
				}
				auto buffer = std::dynamic_pointer_cast<PrivateBuffer>(resources.buffers[binding.index].first);
				if (!buffer) {
					continue;
				}
				if (buffer->hazardTrackingMode() == HazardTrackingMode::HazardTrackingModeUntracked) {
					untracked = true;
					continue;
				}
				fn(buffer->hazardRange(resources.buffers[binding.index].second), VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
			} else if (binding.type == BindingType::Texture) {
				for (size_t index = binding.index; index < resources.textures.size() && index - binding.index < binding.arrayLength; ++index) {
					auto texture = std::dynamic_pointer_cast<PrivateTexture>(resources.textures[index]);
					if (!texture || !textureFitsBinding(info, binding, *texture)) {
						continue;
					}
					if (texture->hazardTrackingMode() == HazardTrackingMode::HazardTrackingModeUntracked) {
						untracked = true;
						continue;
					}
					VkAccessFlags2 access = textureAccessFlags(binding.textureAccessType);
					fn(texture->hazardRange(), access);
				}
			}
		}

		// the resources recorded for the argument buffers are reached like the ones bound by index
		for (const auto& argumentBuffer: info.argumentBuffers) {
			if (info.usesResourceHeap || !argumentBuffer.membersHaveBindings) {
				continue;
			}
			auto table = argumentTableOf(resources, argumentBuffer);
			if (!table) {
				continue;
			}
			for (const auto& member: argumentBuffer.members) {
				if (member.kind == ArgumentBufferMemberKind::Sampler || member.kind == ArgumentBufferMemberKind::Data) {
					continue;
				}
				for (size_t element = 0; element < member.arrayLength; ++element) {
					std::shared_ptr<Resource> resource;
					size_t offset = 0;
					VkAccessFlags2 access = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
					if (member.kind == ArgumentBufferMemberKind::Pointer) {
						auto entry = table->buffer(member.id + element);
						resource = entry.buffer;
						offset = entry.offset;
						access = member.writable ? access : VK_ACCESS_2_SHADER_READ_BIT;
					} else {
						resource = table->texture(member.id + element);
						access = textureAccessFlags(member.textureAccessType);
					}
					if (!resource) {
						continue;
					}
					if (resource->hazardTrackingMode() == HazardTrackingMode::HazardTrackingModeUntracked) {
						untracked = true;
					} else if (auto buffer = std::dynamic_pointer_cast<PrivateBuffer>(resource)) {
						fn(buffer->hazardRange(offset), access);
					} else if (auto texture = std::dynamic_pointer_cast<PrivateTexture>(resource)) {
						fn(texture->hazardRange(), access);
					}
				}
			}
		}
		return untracked;
	}

	/**
	 * What a resource declared with useResource: or useHeap: is accessed with, for the stages that may reach it.
	 * Metal asks for the declaration because the resource is reached through memory the encoder cannot see into
	 * (an argument buffer, a pointer written into a buffer), so nothing but the declaration says it is used.
	 */
	inline VkAccessFlags2 resourceUsageAccess(ResourceUsage usage) {
		VkAccessFlags2 access = 0;
		if (!!(usage & (ResourceUsage::Read | ResourceUsage::Sample))) {
			access |= VK_ACCESS_2_SHADER_READ_BIT;
		}
		if (!!(usage & ResourceUsage::Write)) {
			access |= VK_ACCESS_2_SHADER_WRITE_BIT;
		}
		return access;
	}

	/**
	 * Adds the range of a resource that `useResource` names to `set`. A heap that is tracked is added whole. Returns false
	 * for a resource that is not tracked (or is neither a buffer, a texture nor a heap): its ordering is not
	 * Indium's to add.
	 */
	inline bool addDeclaredResource(HazardAccessSet& set, const std::shared_ptr<Resource>& resource, ResourceUsage usage, VkPipelineStageFlags2 stages) {
		if (!resource || resource->hazardTrackingMode() == HazardTrackingMode::HazardTrackingModeUntracked) {
			return false;
		}
		auto access = resourceUsageAccess(usage);
		if (auto buffer = std::dynamic_pointer_cast<PrivateBuffer>(resource)) {
			set.add(buffer->hazardRange(), stages, access);
			return true;
		}
		if (auto texture = std::dynamic_pointer_cast<PrivateTexture>(resource)) {
			set.add(texture->hazardRange(), stages, access);
			return true;
		}
		return false;
	}

	inline bool addDeclaredHeap(HazardAccessSet& set, const std::shared_ptr<Heap>& heap, VkPipelineStageFlags2 stages) {
		auto privateHeap = std::dynamic_pointer_cast<PrivateHeap>(heap);
		// a heap's resources take the heap's mode unless they say otherwise, and an untracked heap's are the application's to order
		if (!privateHeap || privateHeap->hazardTrackingMode() != HazardTrackingMode::HazardTrackingModeTracked) {
			return false;
		}
		set.add(HazardRange::memory(privateHeap->memory(), privateHeap->memoryOffset(0), privateHeap->memoryOffset(0) + privateHeap->size()), stages, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
		return true;
	}

	static constexpr std::array<VkDescriptorPoolSize, 7> poolSizes {
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 512 },
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 512 },
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 512 },
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_SAMPLER, 512 },
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 512 },
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 512 },
		VkDescriptorPoolSize { VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 512 },
	};

	/**
	 * The descriptor pools of one encoder. An encoder allocates descriptor sets for every draw or
	 * dispatch, so a fixed-size pool runs out; this adds a pool whenever the current one is
	 * exhausted. The sets stay valid until the chain is destroyed with its encoder, which the
	 * command buffer keeps alive until it completes.
	 */
	class DescriptorPoolChain {
		INDIUM_PREVENT_COPY(DescriptorPoolChain);

	private:
		VkDevice _device;
		std::vector<VkDescriptorPool> _pools;
		// the groups taken from pipelines' recyclers, to be given back with the chain
		std::vector<std::pair<std::shared_ptr<DescriptorSetRecycler>, std::vector<VkDescriptorSet>>> _borrowed;

		// A pool of the usual size, or, for sets with arrays of descriptors that do not fit one, a pool with room for
		// several such sets (`needed` is how many descriptors of each type one allocation takes).
		void addPool(const std::vector<VkDescriptorPoolSize>& needed = {}, uint32_t setsPerAllocation = 1) {
			std::vector<VkDescriptorPoolSize> sizes(poolSizes.begin(), poolSizes.end());
			uint32_t maxSets = 64;
			bool large = false;
			for (const auto& need: needed) {
				for (auto& size: sizes) {
					if (size.type == need.type && need.descriptorCount > size.descriptorCount) {
						large = true;
					}
				}
			}
			if (large) {
				// room for several allocations like this one, of every type, as the sets of a draw have all of them
				maxSets = largeSetsPerPool * setsPerAllocation;
				for (const auto& need: needed) {
					for (auto& size: sizes) {
						if (size.type == need.type) {
							size.descriptorCount = std::max(size.descriptorCount, need.descriptorCount * largeSetsPerPool);
						}
					}
				}
			}

			VkDescriptorPoolCreateInfo createInfo {};
			createInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			createInfo.poolSizeCount = sizes.size();
			createInfo.pPoolSizes = sizes.data();
			createInfo.maxSets = maxSets;

			VkDescriptorPool pool = VK_NULL_HANDLE;
			if (DynamicVK::vkCreateDescriptorPool(_device, &createInfo, nullptr, &pool) != VK_SUCCESS) {
				throw std::runtime_error("Failed to create a descriptor pool");
			}
			_pools.push_back(pool);
		};

		static constexpr uint32_t largeSetsPerPool = 8;

	public:
		explicit DescriptorPoolChain(VkDevice device): _device(device) {};

		~DescriptorPoolChain() {
			for (auto& [recycler, sets]: _borrowed) {
				recycler->give(sets);
			}
			for (auto pool: _pools) {
				DynamicVK::vkDestroyDescriptorPool(_device, pool, nullptr);
			}
		};

		/** As below, with sets that earlier draws of the same pipeline are done with, where it has any to give. */
		template<typename Needed>
		void allocate(const std::shared_ptr<DescriptorSetRecycler>& recycler, const VkDescriptorSetLayout* layouts, uint32_t count, VkDescriptorSet* sets, Needed&& needed) {
			if (!recycler->take(layouts, count, sets, needed)) {
				allocate(layouts, count, sets, needed());
				return;
			}
			auto it = std::find_if(_borrowed.begin(), _borrowed.end(), [&](const auto& entry) { return entry.first == recycler; });
			if (it == _borrowed.end()) {
				it = _borrowed.emplace(_borrowed.end(), recycler, std::vector<VkDescriptorSet> {});
			}
			it->second.insert(it->second.end(), sets, sets + count);
		};

		void allocate(const VkDescriptorSetLayout* layouts, uint32_t count, VkDescriptorSet* sets, const std::vector<VkDescriptorPoolSize>& needed = {}) {
			if (_pools.empty()) {
				addPool();
			}

			VkDescriptorSetAllocateInfo allocateInfo {};
			allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			allocateInfo.descriptorSetCount = count;
			allocateInfo.pSetLayouts = layouts;

			allocateInfo.descriptorPool = _pools.back();
			auto result = DynamicVK::vkAllocateDescriptorSets(_device, &allocateInfo, sets);
			if (result == VK_ERROR_OUT_OF_POOL_MEMORY || result == VK_ERROR_FRAGMENTED_POOL) {
				addPool(needed, count);
				allocateInfo.descriptorPool = _pools.back();
				result = DynamicVK::vkAllocateDescriptorSets(_device, &allocateInfo, sets);
			}
			if (result != VK_SUCCESS) {
				throw std::runtime_error("Failed to allocate descriptor sets");
			}
		};
	};

	/**
	 * How many descriptors of each type one allocation of the sets of `functionInfos` takes: a pool of the usual size
	 * may be too small for it when a set has arrays of resources.
	 */
	template<size_t count>
	std::vector<VkDescriptorPoolSize> descriptorCounts(const std::array<std::reference_wrapper<const FunctionInfo>, count>& functionInfos) {
		std::map<VkDescriptorType, uint32_t> totals;
		for (const FunctionInfo& info: functionInfos) {
			if (addressBlockSize(info) > 0) {
				totals[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] += 1;
			}
			for (const auto& binding: info.bindings) {
				if (binding.type == BindingType::Texture) {
					totals[textureDescriptorType(binding)] += binding.arraySize * binding.arrayLength;
				} else if (binding.type == BindingType::Sampler) {
					totals[VK_DESCRIPTOR_TYPE_SAMPLER] += binding.arrayLength;
				} else if (binding.type == BindingType::InputAttachment) {
					totals[VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT] += 1;
				}
			}
			for (const auto& argumentBuffer: info.argumentBuffers) {
				if (info.usesResourceHeap || !argumentBuffer.membersHaveBindings) {
					continue;
				}
				for (const auto& member: argumentBuffer.members) {
					if (member.kind == ArgumentBufferMemberKind::Pointer || member.kind == ArgumentBufferMemberKind::Data) {
						continue;
					}
					auto type = member.kind == ArgumentBufferMemberKind::Sampler ? VK_DESCRIPTOR_TYPE_SAMPLER : textureDescriptorType(bindingOfMember(member));
					totals[type] += member.arrayLength;
				}
			}
		}
		std::vector<VkDescriptorPoolSize> sizes;
		for (const auto& [type, descriptors]: totals) {
			sizes.push_back(VkDescriptorPoolSize { type, descriptors });
		}
		return sizes;
	}

	/**
	 * Writes the per-draw texture flags of a function (FunctionReflection::textureFlags) as push constants, for the
	 * draw or dispatch that follows: for each texture index of the function, whether no texture is bound to it (a
	 * texture of the wrong type for the argument counts as none, as the descriptor write treats it), and whether
	 * the texture bound for writing is an sRGB one that the shader has to write encoded. Nothing for a function
	 * without the flags.
	 */
	inline void pushTextureFlags(VkCommandBuffer commandBuffer, VkPipelineLayout layout, VkShaderStageFlags stage, const FunctionInfo& info, const FunctionResources& resources) {
		if (!info.textureFlags) {
			return;
		}
		const auto& flags = *info.textureFlags;
		std::vector<uint32_t> block(flags.pushConstantSize / 4, 0);
		uint32_t* nullBits = block.data() + (flags.nullMaskOffset - flags.pushConstantOffset) / 4;
		uint32_t* srgbBits = block.data() + (flags.srgbWriteMaskOffset - flags.pushConstantOffset) / 4;
		for (const auto& binding: info.bindings) {
			if (binding.type != BindingType::Texture) {
				continue;
			}
			for (size_t index = binding.index; index < 128 && index - binding.index < binding.arrayLength; ++index) {
				std::shared_ptr<PrivateTexture> texture;
				if (index < resources.textures.size()) {
					texture = std::dynamic_pointer_cast<PrivateTexture>(resources.textures[index]);
				}
				const uint32_t bit = 1u << (index % 32);
				if (!texture || !textureFitsBinding(info, binding, *texture)) {
					nullBits[index / 32] |= bit;
				} else if ((binding.textureAccessType == TextureAccessType::Write || binding.textureAccessType == TextureAccessType::ReadWrite) && texture->storesSrgb()) {
					srgbBits[index / 32] |= bit;
				}
			}
		}
		DynamicVK::vkCmdPushConstants(commandBuffer, layout, stage, flags.pushConstantOffset, flags.pushConstantSize, block.data());
	}

	template<size_t setCount>
	std::array<VkDescriptorSet, setCount> createDescriptorSets(std::array<VkDescriptorSetLayout, setCount>& setLayouts, const std::shared_ptr<DescriptorSetRecycler>& recycler, DescriptorPoolChain& pools, std::shared_ptr<PrivateDevice> privateDevice, const std::array<std::reference_wrapper<const FunctionResources>, setCount>& funcResources, const std::array<std::reference_wrapper<const FunctionInfo>, setCount>& functionInfos, std::vector<std::shared_ptr<Buffer>>& keepAliveBuffers, ScratchArena& scratch, const std::vector<std::shared_ptr<Texture>>* inputAttachments = nullptr, VkFormatFeatureFlags2 imageblockStorageRequirements = 0) {
		std::array<VkDescriptorSet, setCount> descriptorSets {};

		pools.allocate(recycler, setLayouts.data(), descriptorSets.size(), descriptorSets.data(), [&] { return descriptorCounts(functionInfos); });

		for (size_t i = 0; i < descriptorSets.size(); ++i) {
			std::vector<VkWriteDescriptorSet> writeDescSet;
			std::forward_list<VkDescriptorBufferInfo> bufInfos;
			std::forward_list<VkDescriptorImageInfo> imageInfos;
			std::forward_list<VkBufferView> bufferViews;

			const FunctionResources& functionResources = funcResources[i];
			const FunctionInfo& funcInfo = functionInfos[i];

			size_t blockSize = addressBlockSize(funcInfo);

			// The block is written even when no buffer at all is bound for the stage: a uniform buffer descriptor that
			// is never written is undefined, and drivers read the addresses through a null pointer (lavapipe faults).
			if (blockSize > 0) {
				// a member the function has no buffer for would dereference address 0
				auto fallback = std::dynamic_pointer_cast<PrivateBuffer>(privateDevice->fallbackBuffer());
				std::vector<uint64_t> addresses(blockSize, fallback->gpuAddress());

				// find the right buffer for each binding (using the binding index)
				size_t ordinal = 0;
				for (size_t j = 0; j < funcInfo.bindings.size(); ++j) {
					auto& bindingInfo = funcInfo.bindings[j];

					if (bindingInfo.type != BindingType::Buffer) {
						continue;
					}

					size_t slot = bindingInfo.addressBlockMember.value_or(ordinal++);

					std::shared_ptr<PrivateBuffer> privateBuf;
					if (bindingInfo.index < functionResources.buffers.size()) {
						privateBuf = std::dynamic_pointer_cast<PrivateBuffer>(functionResources.buffers[bindingInfo.index].first);
					}
					if (privateBuf) {
						addresses[slot] = privateBuf->gpuAddress() + functionResources.buffers[bindingInfo.index].second;
					}
				}

				// the pointer members of the argument buffers hold the buffers their ArgumentEncoder recorded
				for (const auto& argumentBuffer: funcInfo.argumentBuffers) {
					auto table = argumentTableOf(functionResources, argumentBuffer);
					if (!table) {
						continue;
					}
					for (const auto& member: argumentBuffer.members) {
						// one read from the argument buffer's memory has no member of the block
						if (member.kind != ArgumentBufferMemberKind::Pointer || !member.addressBlockMember) {
							continue;
						}
						auto entry = table->buffer(member.id);
						if (auto privateBuf = std::dynamic_pointer_cast<PrivateBuffer>(entry.buffer)) {
							addresses[*member.addressBlockMember] = privateBuf->gpuAddress() + entry.offset;
						}
					}
				}

				// the arena keeps the table alive until the operation is completed
				auto table = scratch.allocateAddressTable(privateDevice, addresses.data(), addresses.size() * sizeof(uint64_t), keepAliveBuffers);
				auto privateAddrBuf = static_cast<PrivateBuffer*>(table.first.get());

				auto& info = bufInfos.emplace_front();
				info.buffer = privateAddrBuf->buffer();
				info.offset = table.second;
				info.range = addresses.size() * sizeof(uint64_t);

				auto& descSet = writeDescSet.emplace_back();
				descSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				descSet.dstSet = descriptorSets[i];
				descSet.dstBinding = 0;
				descSet.dstArrayElement = 0;
				descSet.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
				descSet.descriptorCount = 1;
				descSet.pBufferInfo = &info;
			}

			std::forward_list<std::vector<VkDescriptorImageInfo>> arrayImageInfos;
			std::forward_list<std::vector<VkBufferView>> arrayBufferViews;

			// writes empty descriptors to every element of an array of resources, which the elements the app encoded overwrite
			// (the writes are applied in order): an element nothing was encoded at, or all of them for an argument buffer
			// whose bytes were copied, then reads as empty instead of as a descriptor that was never written
			auto writeEmptyArray = [&](const ArgumentBufferMember& member) {
				auto binding = bindingOfMember(member);
				auto& descSet = writeDescSet.emplace_back();
				descSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				descSet.dstSet = descriptorSets[i];
				descSet.dstBinding = member.internalIndex;
				descSet.dstArrayElement = 0;
				descSet.descriptorCount = member.arrayLength;
				if (member.kind == ArgumentBufferMemberKind::Sampler) {
					auto fallback = std::dynamic_pointer_cast<PrivateSamplerState>(privateDevice->fallbackSampler());
					VkDescriptorImageInfo info {};
					info.sampler = fallback->sampler();
					descSet.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
					descSet.pImageInfo = arrayImageInfos.emplace_front(member.arrayLength, info).data();
				} else if (member.texelBuffer) {
					descSet.descriptorType = textureDescriptorType(binding);
					descSet.pTexelBufferView = arrayBufferViews.emplace_front(member.arrayLength, VkBufferView(VK_NULL_HANDLE)).data();
				} else {
					VkDescriptorImageInfo info {};
					info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
					descSet.descriptorType = textureDescriptorType(binding);
					descSet.pImageInfo = arrayImageInfos.emplace_front(member.arrayLength, info).data();
				}
			};

			// writes `texture` (null when none is bound) to the descriptor of `bindingInfo` at the array element `element`
			auto writeTexture = [&](const BindingDescriptor& bindingInfo, std::shared_ptr<PrivateTexture> privateTexture, uint32_t element) {
					// a texture of another type than the binding's is for another argument at its index, and this one is unbound
					if (privateTexture && !textureFitsBinding(funcInfo, bindingInfo, *privateTexture)) {
						privateTexture = nullptr;
					}
					// without nullDescriptor, an unbound texture can only be left unwritten
					if (!privateTexture && !privateDevice->nullDescriptorEnabled()) {
						return;
					}

					// a texture_buffer is bound through the buffer view of its texture and any other texture through
					// its image view (a storage image may not be swizzled, so it never gets the view a sampler reads
					// through). A texture of the other kind has no such view, which is left unwritten like an unbound one.
					bool sampled = bindingInfo.textureAccessType == TextureAccessType::Sample
						|| bindingInfo.textureAccessType == TextureAccessType::Fetch;
					if (imageblockStorageRequirements && privateTexture && !sampled && !bindingInfo.texelBuffer) {
						auto access = bindingInfo.textureAccessType;
						auto reads = access == TextureAccessType::Read || access == TextureAccessType::ReadWrite;
						auto writes = access == TextureAccessType::Write || access == TextureAccessType::ReadWrite;
						VkFormatFeatureFlags2 required = 0;
						if (reads) required |= VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT;
						if (writes) required |= VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
						required &= imageblockStorageRequirements;
						if (required) privateTexture->requireFormatlessStorageAccess(required);
					}
					VkImageView imageView = VK_NULL_HANDLE;
					VkBufferView bufferView = VK_NULL_HANDLE;
					if (bindingInfo.arraySize > 1 && (privateTexture || bindingInfo.arrayLength > 1)) {
						// one image per level; a level the texture does not have repeats its last one, which a descriptor
						// that the shader may index has to be (the level is the shader's to keep in range)
						auto& infos = arrayImageInfos.emplace_front();
						for (uint32_t level = 0; level < bindingInfo.arraySize; ++level) {
							auto& info = infos.emplace_back();
							info.imageView = privateTexture ? privateTexture->storageLevelImageView(level) : VK_NULL_HANDLE;
							info.imageLayout = privateTexture ? privateTexture->imageLayout() : VK_IMAGE_LAYOUT_GENERAL;
						}
						auto& descSet = writeDescSet.emplace_back();
						descSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
						descSet.dstSet = descriptorSets[i];
						descSet.dstBinding = bindingInfo.internalIndex;
						descSet.dstArrayElement = element * bindingInfo.arraySize;
						descSet.descriptorType = textureDescriptorType(bindingInfo);
						descSet.descriptorCount = bindingInfo.arraySize;
						descSet.pImageInfo = infos.data();
						return;
					}
					if (privateTexture) {
						if (bindingInfo.texelBuffer) {
							bufferView = privateTexture->bufferView();
						} else if (funcInfo.atomic64ImageBindings.count(bindingInfo.internalIndex)) {
							imageView = privateTexture->atomic64ImageView();
							if (!imageView) throw std::runtime_error("A ulong texture atomic binding requires an RG32Uint texture with ShaderAtomic usage and an R64_UINT view");
						} else {
							imageView = bindingInfo.textureAccessType == TextureAccessType::Fetch ? privateTexture->fetchImageView()
								: bindingInfo.pixelSampled ? privateTexture->pixelSampledImageView()
								: sampled ? privateTexture->sampledImageView() : privateTexture->storageImageView();
						}
						if (bufferView == VK_NULL_HANDLE && imageView == VK_NULL_HANDLE && !privateDevice->nullDescriptorEnabled()) {
							return;
						}
					}

					auto& descSet = writeDescSet.emplace_back();
					descSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
					descSet.dstSet = descriptorSets[i];
					descSet.dstBinding = bindingInfo.internalIndex;
					descSet.dstArrayElement = element;
					descSet.descriptorType = textureDescriptorType(bindingInfo);
					descSet.descriptorCount = 1;

					if (bindingInfo.texelBuffer) {
						descSet.pTexelBufferView = &bufferViews.emplace_front(bufferView);
					} else {
						auto& info = imageInfos.emplace_front();
						info.imageView = imageView;
						info.imageLayout = privateTexture ? privateTexture->imageLayout() : VK_IMAGE_LAYOUT_GENERAL;
						descSet.pImageInfo = &info;
					}
			};

			// writes `sampler` (the fallback when null) to the descriptor at `internalIndex`, array element `element`
			auto writeSampler = [&](size_t internalIndex, std::shared_ptr<SamplerState> sampler, uint32_t element) {
					if (!sampler) {
						sampler = privateDevice->fallbackSampler();
					}
					auto privateSampler = std::dynamic_pointer_cast<PrivateSamplerState>(sampler);

					auto& info = imageInfos.emplace_front();
					bool comparison = funcInfo.comparisonSamplerBindings.count(internalIndex) != 0
						|| (funcInfo.comparisonSamplersUntraced && privateSampler->hasCompareFunction());
					info.sampler = funcInfo.lodQuerySamplerBindings.count(internalIndex) ? privateSampler->lodQuerySampler()
						: comparison ? privateSampler->comparisonSampler() : privateSampler->sampler();

					auto& descSet = writeDescSet.emplace_back();
					descSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
					descSet.dstSet = descriptorSets[i];
					descSet.dstBinding = internalIndex;
					descSet.dstArrayElement = element;
					descSet.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
					descSet.descriptorCount = 1;
					descSet.pImageInfo = &info;
			};

			for (size_t j = 0; j < funcInfo.bindings.size(); ++j) {
				auto& bindingInfo = funcInfo.bindings[j];

				if (bindingInfo.type == BindingType::Texture) {
					for (uint32_t element = 0; element < bindingInfo.arrayLength; ++element) {
						std::shared_ptr<PrivateTexture> privateTexture;
						if (bindingInfo.index + element < functionResources.textures.size()) {
							privateTexture = std::dynamic_pointer_cast<PrivateTexture>(functionResources.textures[bindingInfo.index + element]);
						}
						writeTexture(bindingInfo, std::move(privateTexture), element);
					}
				} else if (bindingInfo.type == BindingType::InputAttachment) {
					// the texture is the render pass's color attachment, set up by the encoder
					std::shared_ptr<PrivateTexture> privateTexture;
					if (inputAttachments && bindingInfo.index < inputAttachments->size()) {
						privateTexture = std::dynamic_pointer_cast<PrivateTexture>((*inputAttachments)[bindingInfo.index]);
					}
					if (!privateTexture) {
						continue;
					}

					auto& info = imageInfos.emplace_front();
					info.imageView = privateTexture->imageView();
					// the layout the subpass's input attachment reference has
					info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

					auto& descSet = writeDescSet.emplace_back();
					descSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
					descSet.dstSet = descriptorSets[i];
					descSet.dstBinding = bindingInfo.internalIndex;
					descSet.dstArrayElement = 0;
					descSet.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
					descSet.descriptorCount = 1;
					descSet.pImageInfo = &info;
				} else if (bindingInfo.type == BindingType::Sampler) {
					// an index of SIZE_MAX means this binding uses an embedded sampler
					for (uint32_t element = 0; element < bindingInfo.arrayLength; ++element) {
						std::shared_ptr<SamplerState> sampler;
						if (bindingInfo.index == SIZE_MAX) {
							sampler = funcInfo.embeddedSamplerStates[bindingInfo.embeddedSamplerIndex];
						} else if (bindingInfo.index + element < functionResources.samplers.size()) {
							sampler = functionResources.samplers[bindingInfo.index + element];
						}
						writeSampler(bindingInfo.internalIndex, std::move(sampler), element);
					}
				}
			}

			// the members of the argument buffers bound at this stage: each is a binding of its own, whose
			// resource is the one the ArgumentEncoder recorded at its id
			for (const auto& argumentBuffer: funcInfo.argumentBuffers) {
				auto table = argumentTableOf(functionResources, argumentBuffer);
				if (table) {
					scratch.arguments.retain(table);
				}
				if (funcInfo.usesResourceHeap || !argumentBuffer.membersHaveBindings) {
					continue;
				}

				for (const auto& member: argumentBuffer.members) {
					if (member.kind == ArgumentBufferMemberKind::Pointer || member.kind == ArgumentBufferMemberKind::Data) {
						continue;
					}
					const auto binding = bindingOfMember(member);
					if (member.arrayLength > 1) {
						writeEmptyArray(member);
					}
					for (size_t element = 0; element < member.arrayLength; ++element) {
						if (member.kind == ArgumentBufferMemberKind::Texture) {
							auto texture = table ? std::dynamic_pointer_cast<PrivateTexture>(table->texture(member.id + element)) : nullptr;
							if (texture || member.arrayLength == 1) {
								writeTexture(binding, std::move(texture), element);
							}
						} else {
							auto sampler = table ? table->sampler(member.id + element) : nullptr;
							if (sampler || member.arrayLength == 1) {
								writeSampler(member.internalIndex, std::move(sampler), element);
							}
						}
					}
				}
			}

			DynamicVK::vkUpdateDescriptorSets(privateDevice->device(), writeDescSet.size(), writeDescSet.data(), 0, nullptr);
		}

		return descriptorSets;
	};

};
