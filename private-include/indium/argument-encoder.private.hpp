#pragma once

#include <indium/argument-encoder.hpp>
#include <indium/buffer.hpp>
#include <indium/library.hpp>
#include <indium/sampler.hpp>
#include <indium/texture.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Indium {
	class PrivateDevice;
	class PrivateBuffer;

	/**
	 * What was encoded into one argument buffer: the resource at each `[[id]]`. It belongs to the buffer and the
	 * offset the argument buffer is at (PrivateBuffer::argumentTable()), not to an encoder. It does not retain what it
	 * references: a resource that is gone reads as nothing set.
	 */
	class ArgumentTable {
	public:
		struct BufferEntry {
			std::shared_ptr<Buffer> buffer;
			size_t offset = 0;
		};

		void setTexture(size_t id, std::shared_ptr<Texture> texture, uint64_t written);
		void setSampler(size_t id, std::shared_ptr<SamplerState> sampler, uint64_t written);
		void setBuffer(size_t id, std::shared_ptr<Buffer> buffer, size_t offset, uint64_t written);

		/** Null (or an empty entry) for an id nothing was set at. */
		std::shared_ptr<Texture> texture(size_t id) const;
		std::shared_ptr<SamplerState> sampler(size_t id) const;
		BufferEntry buffer(size_t id) const;

		/**
		 * Takes what the argument buffer's memory holds at the slot of `id` when it is not what an encoder wrote
		 * there last: the resource `value` names (a resource ID, or an address for a pointer), or nothing.
		 */
		void sync(size_t id, ArgumentBufferMemberKind kind, uint64_t value);

		/** Adds every resource the table references to `textures` (the textures) and `others` (the samplers and buffers). */
		void collect(std::vector<std::shared_ptr<Texture>>& textures, std::vector<std::shared_ptr<void>>& others) const;

		/** A number that changes with every set, so a holder of a copy of what the table references can tell it is stale. */
		uint64_t revision() const;

	private:
		mutable std::mutex _mutex;
		uint64_t _revision = 0;
		// Weak, like Metal, which does not retain encoded resources: a strong reference would keep a buffer alive that is
		// both an argument buffer and what one of its pointers points to. A draw or dispatch keeps what it binds
		// alive (ArgumentRetention).
		struct WeakBufferEntry {
			std::weak_ptr<Buffer> buffer;
			size_t offset = 0;
		};
		std::unordered_map<size_t, std::weak_ptr<Texture>> _textures;
		std::unordered_map<size_t, std::weak_ptr<SamplerState>> _samplers;
		std::unordered_map<size_t, WeakBufferEntry> _buffers;
		// what each slot of the argument buffer's memory held when the entry was last set
		std::unordered_map<size_t, uint64_t> _written;
	};

	/** Makes `address` values written into an argument buffer resolve to `buffer`. */
	void registerBufferAddress(const std::shared_ptr<PrivateBuffer>& buffer, uint64_t address, size_t length);

	/**
	 * Takes what the app wrote to the argument buffer's memory at `offset` of `buffer` into the table of that
	 * buffer and offset (ArgumentTable::sync()), creating it if the memory holds anything.
	 */
	std::shared_ptr<ArgumentTable> syncedArgumentTable(PrivateBuffer& buffer, size_t offset, const ArgumentBufferInfo& info);

	/**
	 * Keeps what the draws and dispatches of an encoder bound through argument buffers alive until the encoder is gone,
	 * which is after its command buffer has completed. The table does not retain what it references, so a table is
	 * read again whenever it changed since the last draw, and every resource it holds is retained once.
	 */
	class ArgumentRetention {
	public:
		void retain(const std::shared_ptr<ArgumentTable>& table);

		/** Every texture retained, for the encoder to tell its command buffer which it used. */
		const std::vector<std::shared_ptr<Texture>>& textures() const { return _textures; }

	private:
		std::unordered_map<const ArgumentTable*, uint64_t> _seen;
		// what _textures and _others hold, so a resource that is in several tables or in the table after several changes is held once
		std::unordered_set<const void*> _held;
		std::vector<std::shared_ptr<Texture>> _textures;
		std::vector<std::shared_ptr<void>> _others;
	};

	class PrivateArgumentEncoder: public ArgumentEncoder {
	public:
		PrivateArgumentEncoder(std::shared_ptr<PrivateDevice> device, ArgumentBufferInfo info);
		PrivateArgumentEncoder(std::shared_ptr<PrivateDevice> device, const ArgumentMemberInfo& type);

		virtual std::shared_ptr<Device> device() override;
		virtual size_t encodedLength() const override;
		virtual size_t alignment() const override;
		virtual void setArgumentBuffer(std::shared_ptr<Buffer> buffer, size_t offset) override;
		virtual void* constantData(size_t index) override;
		virtual std::shared_ptr<ArgumentEncoder> newArgumentEncoder(size_t index) override;
		virtual void setBuffer(std::shared_ptr<Buffer> buffer, size_t offset, size_t index) override;
		virtual void setBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers, const std::vector<size_t>& offsets, Range<size_t> range) override;
		virtual void setTexture(std::shared_ptr<Texture> texture, size_t index) override;
		virtual void setTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) override;
		virtual void setSamplerState(std::shared_ptr<SamplerState> state, size_t index) override;
		virtual void setSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) override;

	private:
		// the member that owns `id`, which has to be of `kind`; throws std::invalid_argument
		const ArgumentBufferMember& memberAt(size_t id, ArgumentBufferMemberKind kind) const;
		ArgumentTable& table() const;
		// writes `value` to the slot of `index` in the buffer's memory, where the buffer is mapped
		void writeSlot(const ArgumentBufferMember& member, size_t index, uint64_t value);

		std::shared_ptr<PrivateDevice> _privateDevice;
		ArgumentBufferInfo _info;
		// the first id of each member, to the member's index in _info.members
		std::map<size_t, size_t> _memberByFirstId;
		std::map<size_t, ArgumentMemberInfo> _nestedBuffers;
		bool _requiresMappedMemory = false;

		std::shared_ptr<PrivateBuffer> _buffer;
		size_t _offset = 0;
		std::shared_ptr<ArgumentTable> _table;
	};
};
