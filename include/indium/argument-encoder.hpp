#pragma once

#include <indium/base.hpp>
#include <indium/types.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace Indium {
	class Buffer;
	class Device;
	class SamplerState;
	class Texture;

	/**
	 * The MTLResourceID of a texture or sampler: a number that is unique among the live ones of both, which an app
	 * may write to an argument buffer's memory in place of using an ArgumentEncoder. 0 for a null resource. The
	 * first call puts the resource into its device's resource heap, and the low 32 bits of the ID are its element
	 * there, which a function compiled from AIR reads the resource through (see Iridium::resourceHeapSet). The ID of
	 * a resource that is gone may be given to a new one, once many others have been released since.
	 */
	uint64_t textureResourceID(const std::shared_ptr<Texture>& texture);
	uint64_t samplerResourceID(const std::shared_ptr<SamplerState>& sampler);

	/**
	 * Writes the resources of an argument buffer, the way MTLArgumentEncoder does: a `constant S&` or `device S&`
	 * argument of a function whose members have an `[[id(n)]]` (Function::newArgumentEncoder()).
	 *
	 * The shader does not read the buffer's memory. The encoder records which resource the app set at which id, and
	 * when the buffer is bound to a draw or dispatch with setBuffer() at the argument buffer's index, indium binds
	 * those resources to the members of the argument buffer. The buffer has to be bound at the offset it was given to
	 * setArgumentBuffer().
	 *
	 * What is recorded belongs to the buffer and its offset, so every encoder that is given the same buffer and
	 * offset writes the same argument buffer, and it stays when the encoder is gone. As in Metal, the resources are
	 * not retained: the app keeps them alive for as long as a command buffer that uses them can run, and one that
	 * was released reads as not set.
	 *
	 * The recorded resources are read when a draw or dispatch is encoded, not when the command buffer runs, which is
	 * when Metal reads the memory of the argument buffer. An encode made after a dispatch call and before the
	 * command buffer is committed is therefore not seen by that dispatch (it is by the next one). The encoder also
	 * writes each resource's ID (textureResourceID(), samplerResourceID()) or address to the buffer's memory, where
	 * the buffer is mapped, and memory the app changed since wins: an argument buffer whose bytes were copied by the
	 * CPU, or written by the app with resource IDs and gpuAddress() values, binds what those values name. Memory is
	 * read at the same time as the recorded resources, so a copy the GPU makes (a blit) is not seen, and a buffer in
	 * private storage only has what an encoder recorded.
	 *
	 * An id that the argument buffer has no member of, or one that holds another kind of resource than the call
	 * sets, is a programming error: the calls throw std::invalid_argument. So does any call made before the
	 * encoder was given a buffer.
	 */
	class ArgumentEncoder {
	public:
		virtual ~ArgumentEncoder() = 0;

		virtual std::shared_ptr<Device> device() = 0;

		/** The number of bytes of a buffer the argument buffer takes, as the compiler lays it out: 8 for every element of every member. */
		virtual size_t encodedLength() const = 0;

		/** The alignment of the offset the argument buffer has in a buffer. */
		virtual size_t alignment() const = 0;

		/**
		 * Makes the encoder write the argument buffer at `offset` of `buffer`, which has to have room for
		 * encodedLength() bytes from there.
		 */
		virtual void setArgumentBuffer(std::shared_ptr<Buffer> buffer, size_t offset) = 0;

		/** Returns mapped storage for a plain-data member. */
		virtual void* constantData(size_t index) = 0;

		/** Makes an encoder for the argument buffer reached by a pointer member. */
		virtual std::shared_ptr<ArgumentEncoder> newArgumentEncoder(size_t index) = 0;

		/**
		 * Sets the member at `index`, an `[[id]]` of a pointer member (an element of an array of them has the id of
		 * the element), to `buffer` at `offset`, or to nothing for a null `buffer`. The address of the buffer is also
		 * written to the argument buffer's memory, at `index * 8` from its start, where the buffer is mapped.
		 */
		virtual void setBuffer(std::shared_ptr<Buffer> buffer, size_t offset, size_t index) = 0;
		virtual void setBuffers(const std::vector<std::shared_ptr<Buffer>>& buffers, const std::vector<size_t>& offsets, Range<size_t> range) = 0;

		/** Sets the texture member at the `[[id]]` `index`. */
		virtual void setTexture(std::shared_ptr<Texture> texture, size_t index) = 0;
		virtual void setTextures(const std::vector<std::shared_ptr<Texture>>& textures, Range<size_t> range) = 0;

		/** Sets the sampler member at the `[[id]]` `index`. */
		virtual void setSamplerState(std::shared_ptr<SamplerState> state, size_t index) = 0;
		virtual void setSamplerStates(const std::vector<std::shared_ptr<SamplerState>>& states, Range<size_t> range) = 0;
	};
};
