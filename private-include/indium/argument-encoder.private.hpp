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

		void setTexture(size_t id, std::shared_ptr<Texture> texture);
		void setSampler(size_t id, std::shared_ptr<SamplerState> sampler);
		void setBuffer(size_t id, std::shared_ptr<Buffer> buffer, size_t offset);

		/** Null (or an empty entry) for an id nothing was set at. */
		std::shared_ptr<Texture> texture(size_t id) const;
		std::shared_ptr<SamplerState> sampler(size_t id) const;
		BufferEntry buffer(size_t id) const;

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
	};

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

		virtual std::shared_ptr<Device> device() override;
		virtual size_t encodedLength() const override;
		virtual size_t alignment() const override;
		virtual void setArgumentBuffer(std::shared_ptr<Buffer> buffer, size_t offset) override;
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

		std::shared_ptr<PrivateDevice> _privateDevice;
		ArgumentBufferInfo _info;
		// the first id of each member, to the member's index in _info.members
		std::map<size_t, size_t> _memberByFirstId;
		size_t _encodedLength = 0;

		std::shared_ptr<PrivateBuffer> _buffer;
		size_t _offset = 0;
		std::shared_ptr<ArgumentTable> _table;
	};
};
