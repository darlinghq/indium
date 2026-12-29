#pragma once

#include <indium/base.hpp>
#include <indium/types.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Indium {
	class ArgumentEncoder;
	class Device;
	class Library;

	/**
	 * A direct member of a structure a function takes in a buffer, as the shader declares it.
	 */
	struct ArgumentMemberInfo {
		size_t offset = 0;
		std::string typeName;
		std::string name;

		enum class Kind: uint8_t {
			Value,
			Struct,
			Array,
			Pointer,
			Texture,
			Sampler,
		};
		enum class Access: uint8_t {
			ReadOnly,
			ReadWrite,
			WriteOnly,
		};

		Kind kind = Kind::Value;
		size_t size = 0;
		size_t alignment = 0;
		size_t arrayLength = 1;
		size_t stride = 0;
		size_t argumentIndex = 0;
		size_t argumentIndexStride = 0;
		Access access = Access::ReadOnly;
		bool argumentBuffer = false;
		std::vector<ArgumentMemberInfo> children;
	};

	enum class ArgumentKind {
		Buffer,
		Texture,
		Sampler,
		/** A vertex function's per-vertex input (a [[attribute(n)]] stage-in member); `index` is the attribute index. */
		VertexInput,
		/** A kernel's dynamically sized [[threadgroup(n)]] pointer. */
		ThreadgroupMemory,
	};

	/**
	 * A buffer, texture, sampler or vertex input argument of a function, as the shader declares it. For
	 * buffers, textures and samplers `index` is the Metal argument table index; for a vertex input it is
	 * the attribute index. `size` and `alignment` describe a buffer's pointee type and are zero for the
	 * other kinds.
	 */
	struct ArgumentInfo {
		ArgumentKind kind = ArgumentKind::Buffer;
		size_t index = 0;
		std::string name;
		std::string typeName;
		size_t size = 0;
		size_t alignment = 0;
		std::vector<ArgumentMemberInfo> members;
		/** The number of consecutive argument-table indices of a texture or sampler array. */
		size_t arrayLength = 1;
		ArgumentMemberInfo::Access access = ArgumentMemberInfo::Access::ReadWrite;
		bool active = true;
		ArgumentMemberInfo bufferData;
	};

	/**
	 * The kind of resource a reflected function reads or writes.
	 */
	enum class BindingType: uint8_t {
		Buffer = 0,
		Texture = 1,
		Sampler = 2,
		VertexInput = 3,
		/**
		 * A fragment function's framebuffer fetch input, `[[color(n)]]` in Metal: the function reads what the
		 * color attachment `index` of the render pass holds at the fragment's position. `internalIndex` is the
		 * descriptor binding of the input attachment (a subpass input in the module, whose InputAttachmentIndex
		 * is `index`). It has no argument to set: indium takes the texture from the render pass. A fragment
		 * function only.
		 */
		InputAttachment = 4,
	};

	/**
	 * How a function uses a texture binding. Only meaningful for
	 * BindingType::Texture. Read, Write and ReadWrite make indium bind the
	 * texture as a storage image, so a wrong value here reads or writes a
	 * resource the shader declared as sampled. Fetch is a texture the function
	 * only reads by integer coordinate and lod, through a sampled image of all
	 * its levels; a cube or cube array is bound as the 2D array of its faces,
	 * as a fetch takes no cube image.
	 */
	enum class TextureAccessType: uint8_t {
		Sample = 0,
		Read = 1,
		Write = 2,
		ReadWrite = 3,
		Fetch = 4,
	};

	/**
	 * One resource a reflected function accesses, in both of the index spaces
	 * indium needs.
	 */
	struct BindingDescriptor {
		/**
		 * The index the caller passes to the matching setter, i.e. the Metal
		 * argument index of the resource. For BindingType::Sampler it is
		 * `SIZE_MAX` when the function uses an embedded sampler, because the
		 * caller supplies no sampler for it.
		 */
		size_t index = 0;

		/**
		 * The Vulkan descriptor binding number this resource occupies in the
		 * descriptor set for the function's stage. Ignored for
		 * BindingType::Buffer, whose addresses all arrive through the single
		 * uniform buffer indium binds for the stage.
		 */
		size_t internalIndex = 0;

		/**
		 * Index into FunctionReflection::embeddedSamplers, or `SIZE_MAX` when
		 * this binding is not an embedded sampler.
		 */
		size_t embeddedSamplerIndex = std::numeric_limits<size_t>::max();

		BindingType type = BindingType::Buffer;
		TextureAccessType textureAccessType = TextureAccessType::Sample;

		/**
		 * Only meaningful for BindingType::Texture: the function declares a texture_buffer, which is bound as a
		 * texel buffer (uniform for Sample and Read, storage for Write and ReadWrite) and has to be a
		 * MTLTextureTypeTextureBuffer texture.
		 */
		bool texelBuffer = false;

		/**
		 * Only meaningful for BindingType::Texture: the number of descriptors the binding is. It is more than one for a
		 * storage texture that the function writes at a level other than 0: the binding is an array with an image per level,
		 * starting at the texture's level 0.
		 */
		uint32_t arraySize = 1;

		/**
		 * Only meaningful for BindingType::Texture: the function samples the texture through a constant sampler that
		 * takes coordinates in texels, so it is bound through a view of its first level and layer.
		 */
		bool pixelSampled = false;

		/**
		 * Only meaningful for BindingType::Texture and BindingType::Sampler: the number of consecutive Metal indices the
		 * argument takes, from `index` on. The binding has
		 * `arraySize` descriptors for each, those of the element at `index` first.
		 */
		uint32_t arrayLength = 1;
		/** Whether the source argument is an array, including an array with one element. */
		bool resourceArray = false;

		/**
		 * Only meaningful for BindingType::Buffer: the member of the address block (the uniform buffer at descriptor
		 * binding 0 that holds the buffer addresses) this buffer's address is written to. When it is not set the
		 * buffer takes the member after the one the previous Buffer binding has, from 0, so the Buffer bindings
		 * have to be in the order of the block. A function that has argument buffers with pointer members needs it
		 * set for every Buffer binding, as their members share the block.
		 */
		std::optional<size_t> addressBlockMember;
	};

	enum class ArgumentBufferMemberKind: uint8_t {
		Texture = 0,
		Sampler = 1,
		/** A `device T*` or `constant T*` member: the address of a buffer. */
		Pointer = 2,
		/** Plain constant data stored in the argument buffer. */
		Data = 3,
	};

	struct ArgumentBufferInfo;

	/**
	 * A member of an argument buffer, one resource (or an array of them) the app encodes with an
	 * ArgumentEncoder at `[[id(n)]]`.
	 */
	struct ArgumentBufferMember {
		std::string name;
		ArgumentBufferMemberKind kind = ArgumentBufferMemberKind::Texture;

		/** The `[[id]]` of element 0. An array member of `arrayLength` elements owns the ids `id` to `id + arrayLength - 1`. */
		size_t id = 0;
		size_t arrayLength = 1;

		/**
		 * Texture and Sampler members: the Vulkan descriptor binding the member occupies, in the descriptor set of
		 * the function's stage. A member that is an array is one binding with `arrayLength` descriptors.
		 */
		size_t internalIndex = 0;

		/** Texture members only: how the function uses the texture (see BindingDescriptor). */
		TextureAccessType textureAccessType = TextureAccessType::Sample;
		/** Texture members only: a texture_buffer, bound as a texel buffer (see BindingDescriptor::texelBuffer). */
		bool texelBuffer = false;

		/**
		 * The member's byte offset in the argument buffer's memory, as the compiler lays it out: 8 bytes for each
		 * element, in declaration order. It is not `id * 8`, as ids may be sparse. Element `j` of an array is at
		 * `offset + 8 * j`.
		 */
		size_t offset = 0;
		/** Data members only: the bytes occupied by one array element. */
		size_t byteSize = sizeof(uint64_t);
		/** Pointer members only: the argument-buffer layout reached through the pointer, when known. */
		std::shared_ptr<ArgumentBufferInfo> nestedArgumentBuffer;

		/**
		 * Pointer members only: the index of the member of the address block that holds the buffer's address. None
		 * when the function reads the address from the argument buffer's memory, where the app or the
		 * ArgumentEncoder writes it.
		 */
		std::optional<size_t> addressBlockMember;
		/** Pointer members only: the function may write through the pointer (it is not `constant` or `const`). */
		bool writable = false;
	};

	/**
	 * An argument buffer a function takes, `constant S& s [[buffer(n)]]` or `device S& s [[buffer(n)]]` with
	 * members that have an `[[id]]`. Unless readsMemory is set it has no buffer binding of its own: the shader does not
	 * read its memory, and indium binds each member from what the app encoded into the buffer with an ArgumentEncoder.
	 */
	struct ArgumentBufferInfo {
		/** The Metal buffer index the app binds the argument buffer at. */
		size_t index = 0;
		std::string name;
		/** The bytes the argument buffer takes (MTLArgumentEncoder's encodedLength): every member lies inside it. */
		size_t encodedLength = 0;
		/** The alignment of the argument buffer's offset in a buffer. A power of two. */
		size_t alignment = 8;
		std::vector<ArgumentBufferMember> members;
		/**
		 * The function also reads the argument buffer's memory (its data members, or pointer members without an
		 * address block member): the Buffer binding at the same index is that memory, bound as any other buffer.
		 */
		bool readsMemory = false;
		/**
		 * Texture and Sampler members have descriptor bindings of their own (ArgumentBufferMember::internalIndex). Not so
		 * for a function made from AIR, which reaches them through the resource heap, if it reads them at all.
		 */
		bool membersHaveBindings = true;
	};

	/**
	 * A member of an argument buffer that no function describes, for Device::newArgumentEncoder()
	 * (MTLArgumentDescriptor).
	 */
	struct ArgumentEncoderMember {
		/** The `[[id]]` of element 0. An array member of `arrayLength` elements owns the ids `id` to `id + arrayLength - 1`. */
		size_t id = 0;
		size_t arrayLength = 1;
		ArgumentBufferMemberKind kind = ArgumentBufferMemberKind::Texture;
		/** Data members only: size and required alignment of one element. */
		size_t byteSize = sizeof(uint64_t);
		size_t alignment = sizeof(uint64_t);
	};

	/**
	 * The state of a sampler declared in the shader source rather than supplied
	 * by the caller. Mirrors the MSL `[[sampler(...)]]` attribute.
	 */
	struct EmbeddedSamplerDescriptor {
		enum class AddressMode: uint8_t {
			ClampToZero = 0,
			ClampToEdge = 1,
			Repeat = 2,
			MirrorRepeat = 3,
			ClampToBorderColor = 4,
		};

		enum class Filter: uint8_t {
			Nearest = 0,
			Linear = 1,
		};

		enum class MipFilter: uint8_t {
			None = 0,
			Nearest = 1,
			Linear = 2,
		};

		enum class CompareFunction: uint8_t {
			None = 0,
			Less = 1,
			LessEqual = 2,
			Greater = 3,
			GreaterEqual = 4,
			Equal = 5,
			NotEqual = 6,
			Always = 7,
			Never = 8,
		};

		enum class BorderColor: uint8_t {
			TransparentBlack = 0,
			OpaqueBlack = 1,
			OpaqueWhite = 2,
		};

		AddressMode widthAddressMode = AddressMode::ClampToEdge;
		AddressMode heightAddressMode = AddressMode::ClampToEdge;
		AddressMode depthAddressMode = AddressMode::ClampToEdge;
		Filter magnificationFilter = Filter::Nearest;
		Filter minificationFilter = Filter::Nearest;
		MipFilter mipmapFilter = MipFilter::None;
		bool usesNormalizedCoordinates = true;
		CompareFunction compareFunction = CompareFunction::None;
		uint8_t anisotropyLevel = 1;
		BorderColor borderColor = BorderColor::TransparentBlack;
		float lodMin = 0.0f;
		float lodMax = 0.0f;
	};

	/**
	 * The scalar types a function constant can have. Each is passed to the pipeline at its own size, a
	 * Bool as a VkBool32.
	 */
	enum class FunctionConstantType: uint8_t {
		Bool = 0,
		Int = 1,
		UInt = 2,
		Float = 3,
		Char = 4,
		UChar = 5,
		Short = 6,
		UShort = 7,
		Half = 8,
		Long = 9,
		ULong = 10,
	};

	/**
	 * A function constant ([[function_constant(n)]]) of a function, as the module declares it.
	 * The module declares two specialization constants for it, and indium sets them when a pipeline
	 * is created from a function made with values.
	 */
	struct FunctionConstantInfo {
		std::string name;
		FunctionConstantType type = FunctionConstantType::Int;

		/** The Metal function constant index. */
		size_t index = 0;

		/**
		 * The SpecId of the constant's value: a scalar of `type` (a VkBool32 for Bool).
		 */
		uint32_t specializationID = 0;

		/**
		 * The SpecId of a VkBool32 that must be true for the module to treat the constant as defined
		 * (is_function_constant_defined); indium sets it for every constant that was given a value.
		 */
		uint32_t definedSpecializationID = 0;

		/**
		 * For a vector constant (float2, ushort4, ...), the SpecIds of its second and later components, each a
		 * scalar of `type`; specializationID is that of the first. Empty for a scalar.
		 */
		std::vector<uint32_t> componentSpecializationIDs;
		bool required = true;

		/** 1 for a scalar, 2 to 4 for a vector. */
		size_t componentCount() const { return 1 + componentSpecializationIDs.size(); }
	};

	/**
	 * Values for the function constants of a function, by index or by name.
	 */
	class FunctionConstantValues {
	public:
		struct Value {
			FunctionConstantType type = FunctionConstantType::Int;

			/**
			 * The value: 0 or 1 for Bool, otherwise the bit pattern of the type in the low bits. For a vector,
			 * its first component.
			 */
			uint64_t bits = 0;

			/** The components of a vector value (of `type` each, as `bits`); empty for a scalar. */
			std::vector<uint64_t> components;

			size_t componentCount() const { return components.empty() ? 1 : components.size(); }
			uint64_t component(size_t index) const { return components.empty() ? bits : components[index]; }
		};

		void setValue(size_t index, FunctionConstantType type, uint64_t bits) { _byIndex[index] = Value { type, bits, {} }; }
		void setValue(const std::string& name, FunctionConstantType type, uint64_t bits) { _byName[name] = Value { type, bits, {} }; }
		/** A value for a vector constant: 2 to 4 components of `type`. */
		void setVectorValue(size_t index, FunctionConstantType type, const std::vector<uint64_t>& components) { _byIndex[index] = vectorValue(type, components); }
		void setVectorValue(const std::string& name, FunctionConstantType type, const std::vector<uint64_t>& components) { _byName[name] = vectorValue(type, components); }
		void reset() { _byIndex.clear(); _byName.clear(); }

		const std::map<size_t, Value>& byIndex() const { return _byIndex; }
		const std::map<std::string, Value>& byName() const { return _byName; }

	private:
		static Value vectorValue(FunctionConstantType type, const std::vector<uint64_t>& components) {
			return Value { type, components.empty() ? 0 : components[0], components };
		}

		std::map<size_t, Value> _byIndex;
		std::map<std::string, Value> _byName;
	};

	/**
	 * One varying that crosses from the vertex stage to the fragment stage: a field of a vertex function's
	 * returned struct, or of a fragment function's stage-in struct.
	 */
	struct StageInterfaceField {
		/**
		 * The name the two stages pair it by: the [[user(name)]] of the field, or the field's own name. A library made
		 * from AIR only has fields of the second kind (Iridium::FunctionInfo::stageInterface).
		 */
		std::string name;

		/** The shader type of the field, as the producer spells it (the pairing needs equal types). */
		std::string type;

		/** The Location of the variable in the module. */
		uint32_t location = 0;

		/** Whether a mesh output or fragment input is per primitive. */
		bool perPrimitive = false;

		bool operator==(const StageInterfaceField& other) const {
			return name == other.name && type == other.type && location == other.location
				&& perPrimitive == other.perPrimitive;
		}
	};

	/**
	 * A kernel argument in threadgroup memory ([[threadgroup(n)]]), whose length in bytes the host sets with
	 * ComputeCommandEncoder::setThreadgroupMemoryLength(). The module declares it as a Workgroup array whose
	 * length, in elements, is a specialization constant; indium sets that constant when it creates the pipeline
	 * for a dispatch, to the number of whole elements in the length set for `index`, and to at least 1.
	 */
	struct ThreadgroupArgumentInfo {
		/** The Metal threadgroup memory index, the one setThreadgroupMemoryLength() takes. */
		size_t index = 0;

		/** The SpecId of the array's length: a 32-bit unsigned integer. */
		uint32_t specializationID = 0;

		/** The size of one element of the array in bytes, as Metal lays it out. */
		size_t elementSize = 0;
	};

	/**
	 * What a producer knows about one function of a module it has already
	 * compiled.
	 */
	struct FunctionReflection {
		/**
		 * The stage this function is entered at. Must be Vertex, Fragment, Kernel,
		 * Object or Mesh. For kernels, indium derives the descriptor set layout, the shader stage
		 * flags and the compute pipeline from it.
		 */
		FunctionType functionType = FunctionType::Invalid;
		PatchType patchType = PatchType::None;
		uint32_t patchControlPointCount = 0;
		std::optional<uint32_t> patchIDPatchLocation;
		std::optional<uint32_t> instanceIDPatchLocation;
		std::optional<uint32_t> baseInstancePatchLocation;

		struct ImageblockInfo {
			uint32_t widthSpecializationID = 0;
			uint32_t heightSpecializationID = 0;
			uint32_t wordCountSpecializationID = 0;
			size_t sampleLength = 0;
			/** Bytes represented by one element of wordCountSpecializationID. Iridium uses four-byte words. */
			size_t storageElementSize = 4;
		};
		std::optional<ImageblockInfo> imageblock;
		bool implicitImageblock = false;
		bool fragmentImageblock = false;
		struct TileAttachmentInfo {
			size_t attachment = 0;
			size_t textureIndex = 0;
			size_t offset = 0;
			size_t size = 0;
			std::string typeName;
			std::string name;
		};
		std::vector<TileAttachmentInfo> tileAttachments;

		/**
		 * Every resource the function accesses, in either order. indium builds
		 * the descriptor set layout for the function's stage from this list and
		 * from nothing else, so a resource the producer omits here is one the
		 * shader cannot reach no matter what the caller binds.
		 */
		std::vector<BindingDescriptor> bindings;
		/** The module indexes the device-wide resource heap with resource IDs read from argument-buffer memory. */
		bool usesResourceHeap = false;

		/**
		 * The samplers the function carries with it. `bindings` entries with an
		 * `index` of `SIZE_MAX` and a `type` of Sampler refer into this list.
		 */
		std::vector<EmbeddedSamplerDescriptor> embeddedSamplers;

		/**
		 * For a vertex function, the varyings it returns and, for a fragment function, the ones it reads,
		 * each at the Location it has in the module. A vertex output and a fragment input are paired by
		 * name and type when a pipeline is made, whatever their Locations, so a fragment function that
		 * has Locations of a different numbering than its vertex function's still reads the right
		 * varyings. A function with none listed (a producer that numbers them consistently) is left as it is.
		 */
		std::vector<StageInterfaceField> stageInterface;

		/**
		 * The function constants the module declares for this function. Their SpecIds must be distinct
		 * and, for a kernel, not 0 to 2, which carry its threadgroup size.
		 */
		std::vector<FunctionConstantInfo> functionConstants;

		/**
		 * For a kernel only: the specialization constants, one per dimension, that hold the grid size the kernel
		 * keeps its threads inside. A kernel that has them skips every thread whose position in the grid is
		 * beyond them, and they default to a value that keeps every thread, so a dispatch of whole
		 * threadgroups sets none. A dispatch of a grid that is not a multiple of the threadgroup size
		 * (Metal's dispatchThreads:) runs whole threadgroups and sets them to the grid size; a kernel without
		 * them cannot be dispatched that way. The ids must be distinct from each other and from the ids of the
		 * function constants, and not 0 to 2.
		 */
		std::optional<std::array<uint32_t, 3>> gridSizeSpecializationIDs;

		/**
		 * For a fragment function only: the specialization constant, a 32-bit unsigned integer, that holds the
		 * number of samples of what the function renders to (MSL's get_num_samples()). Vulkan has no shader
		 * builtin for it, so a render pipeline sets it to its raster sample count. The id must be distinct from
		 * the ids of the function constants.
		 */
		std::optional<uint32_t> numSamplesSpecializationID;

		/**
		 * Where the function reads the per-draw texture flags that tell it which of its texture arguments are unbound
		 * (MSL's is_null_texture) and which of the textures it writes are sRGB and have to be written encoded: two
		 * 128-bit vectors with one bit per Metal texture index (0 to 127), in a push constant block. The function
		 * has none when it neither tests a texture for null nor writes a colour texture. The encoder writes the
		 * block before each draw or dispatch.
		 */
		struct TextureFlags {
			/// The byte offset and size of the push constant range of the function's stage.
			uint32_t pushConstantOffset = 0;
			uint32_t pushConstantSize = 0;
			/// The byte offsets, from the start of the push constants, of the vector of bits that say a texture index
			/// has no texture bound, and of the one that says the texture bound for writing is sRGB. Each is 16 bytes.
			uint32_t nullMaskOffset = 0;
			uint32_t srgbWriteMaskOffset = 0;
		};
		std::optional<TextureFlags> textureFlags;

		/**
		 * For a kernel only: its threadgroup memory arguments. Their indices must be distinct, and their
		 * SpecIds distinct from each other and from the ids above, and not 0 to 2.
		 */
		std::vector<ThreadgroupArgumentInfo> threadgroupArguments;
		/** Bytes of threadgroup storage declared by the function itself. */
		size_t staticThreadgroupMemoryLength = 0;

		/**
		 * For a kernel only: the most threads a threadgroup of it may have, as its source declares it (MSL's
		 * [[max_total_threads_per_threadgroup(N)]]), or 0 when it declares none. A compute pipeline of the
		 * function allows no more than this.
		 */
		size_t maxTotalThreadsPerThreadgroup = 0;

		/** For an object function: the most mesh threadgroups it may emit, or 0 when not declared. */
		size_t maxTotalThreadgroupsPerMeshGrid = 0;

		/** Object payload size and alignment, or zero when the function has no payload. */
		size_t payloadMemoryLength = 0;
		size_t payloadMemoryAlignment = 0;

		/** Workgroup memory added by mesh output lowering. */
		size_t meshSharedMemoryLength = 0;

		/**
		 * The buffers, textures, samplers and vertex inputs the function declares, which
		 * Function::argumentInfo() returns. Two arguments of a function may not have the same kind and
		 * index, and a vertex input belongs to a vertex function only. A vertex input or a texture whose
		 * `typeName` is empty is given the type the module declares for it (such as `float4`, or
		 * `texture2d<float, sample>`), when the module tells.
		 */
		std::vector<ArgumentInfo> arguments;

		/**
		 * The argument buffers the function takes, which Function::argumentBuffers() returns and
		 * Function::newArgumentEncoder() makes encoders for. Their buffer indices must be distinct from each
		 * other and from the index of every Buffer binding; their members' ids must not overlap (an array
		 * member owns a range of ids), nor their byte ranges, which have to lie inside the encoded length, and their descriptor bindings (Texture and Sampler members) must be
		 * distinct from those of the other bindings. A member has an arrayLength of at least 1.
		 */
		std::vector<ArgumentBufferInfo> argumentBuffers;
	};

	/**
	 * The reflection indium needs to run a module some other producer compiled.
	 *
	 * This is a description of a module, not a serialization format. A producer
	 * that emits a document, a text section or a binary blob is free to do so;
	 * reading that document is the caller's job, and the caller hands indium
	 * these values. indium therefore has no opinion about the wire format, and
	 * no dependency on whatever the producer uses to express it.
	 *
	 * A module usually has one entry point, in which case this has one entry.
	 */
	struct LibraryReflection {
		/**
		 * Per-function reflection, keyed by the name the function is entered
		 * with. The key must be the entry point name as it appears in the
		 * module, because that is the name indium hands to
		 * `vkCreateComputePipelines`/`vkCreateGraphicsPipelines` as `pName`.
		 */
		std::unordered_map<std::string, FunctionReflection> functions;

		/** Separate Vulkan modules for entry points, keyed by function name. */
		std::unordered_map<std::string, std::vector<uint8_t>> entryPointModules;

		/** Apply Metal LOD query semantics to OpImageQueryLod emitted by a Metal source compiler. */
		bool metalTextureLodQueries = false;
	};

	class Function {
	public:
		virtual ~Function() = 0;

		virtual std::shared_ptr<Device> device() = 0;

		virtual FunctionType functionType() const = 0;

		// the buffer, texture and sampler arguments the function declares, for pipeline reflection
		virtual const std::vector<ArgumentInfo>& argumentInfo() const = 0;

		/** The function constants the function declares, in no particular order. */
		virtual const std::vector<FunctionConstantInfo>& functionConstants() const = 0;

		/** The argument buffers the function takes (FunctionReflection::argumentBuffers). */
		virtual const std::vector<ArgumentBufferInfo>& argumentBuffers() const = 0;

		/**
		 * An encoder for the argument buffer the function takes at the Metal buffer index `bufferIndex`
		 * (MTLFunction's newArgumentEncoderWithBufferIndex:).
		 *
		 * @returns nullptr if the function takes no argument buffer at that index.
		 */
		virtual std::shared_ptr<ArgumentEncoder> newArgumentEncoder(size_t bufferIndex) = 0;

		INDIUM_PROPERTY_READONLY(std::string, n, N,ame);
	};

	class Library {
	public:
		virtual ~Library() = 0;

		virtual std::shared_ptr<Function> newFunction(const std::string& name) = 0;

		/**
		 * A function specialized with `values`: pipelines made from it run the shader with those function
		 * constants. A constant without a value is undefined, which a shader may test for.
		 *
		 * Values for constants the function does not declare are ignored, so one set of values can serve
		 * several functions.
		 *
		 * @returns nullptr if the library has no such function, or, with `errorMessage` set, if a value
		 *          has another type than the constant it names.
		 */
		virtual std::shared_ptr<Function> newFunction(const std::string& name, const FunctionConstantValues& values, std::string* errorMessage = nullptr) = 0;

		virtual std::shared_ptr<Device> device() = 0;

		/** The names of the functions newFunction can make, in no particular order. */
		virtual std::vector<std::string> functionNames() const = 0;

		/** Whether this came from a dynamic Metal library container. */
		virtual bool isDynamic() const = 0;
		virtual const std::string& installName() const = 0;
		virtual const std::vector<std::string>& dynamicDependencies() const = 0;
		virtual const std::vector<std::string>& importedFunctions() const = 0;
		virtual const std::vector<std::string>& exportedFunctions() const = 0;
	};
};
