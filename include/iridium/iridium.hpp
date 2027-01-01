#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include <vector>
#include <optional>
#include <unordered_map>
#include <string>

namespace Iridium {
	bool init();
	void finit();

	/**
	 * Limits that stop the translation of a broken or hostile library. The counts apply to each function on its own
	 * (parsing and lowering each get them afresh); the input size, the function table and the size of the module
	 * made apply to the whole library. `totalBytes` is a running total of the sizes of the buffers and instructions
	 * made, not the memory in use.
	 */
	struct TranslationLimits {
		uint64_t steps = UINT64_C(1000000000);
		uint64_t nestingDepth = UINT64_C(65536);
		uint64_t types = UINT64_C(4000000);
		uint64_t instructions = UINT64_C(16000000);
		uint64_t totalBytes = UINT64_C(2147483648);
		uint64_t outputBytes = UINT64_C(536870912);
		const uint32_t* cancelFlag = nullptr;
	};

	enum class FunctionType {
		Vertex = 1,
		Fragment = 2,
		Kernel = 3,
		// a [[visible]] function: not an entry point, but what a function table entry or a direct call of an entry
		// function can name. Its FunctionInfo has nothing but the type.
		Visible = 4,
		PostTessellationVertex = 5,
		Mesh = 6,
		Object = 7,
	};

	enum class PatchTopology {
		None,
		Triangle,
		Quad,
	};

	enum class BindingType {
		Buffer,
		Texture,
		Sampler,
		VertexInput,
		// a fragment function's framebuffer fetch input ([[color(n)]]): `index` is the color attachment n, `internalIndex`
		// the descriptor binding of its subpass input
		InputAttachment,
	};

	enum class TextureAccessType {
		Sample,
		Read,
		Write,
		ReadWrite,
		Fetch,
	};

	struct BindingInfo {
		BindingType type;
		size_t index;
		size_t internalIndex;
		TextureAccessType textureAccessType;
		size_t embeddedSamplerIndex;
		// a texture_buffer: bound as a texel buffer instead of an image (Sample means uniform, otherwise storage)
		bool texelBuffer = false;
		// the number of descriptors the binding is: more than one for a storage texture that a kernel writes at a level only
		// known at run time, which is an array of images with one image per level, starting at level 0
		uint32_t arraySize = 1;
		// a texture the function samples through a constant sampler that takes coordinates in texels: Vulkan samples
		// such a texture only through a view of one level and one layer
		bool pixelSampled = false;
		// a texture or a sampler: the number of consecutive Metal indices the argument takes, from `index` on, which is more
		// than one for an array of textures or samplers. The binding has arraySize descriptors for each, in their order.
		uint32_t arrayLength = 1;
	};

	struct EmbeddedSampler {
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

		AddressMode widthAddressMode;
		AddressMode heightAddressMode;
		AddressMode depthAddressMode;
		Filter magnificationFilter;
		Filter minificationFilter;
		MipFilter mipmapFilter;
		bool usesNormalizedCoordinates;
		CompareFunction compareFunction;
		uint8_t anisotropyLevel;
		BorderColor borderColor;
		float lodMin;
		float lodMax;
	};

	// A direct member of a structure passed in a buffer, as the shader declares it.
	struct StructMemberInfo {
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
		/** Struct members, or the one element or pointee type of an array or pointer. */
		std::vector<StructMemberInfo> children;
	};

	// A buffer, texture or sampler argument of a function, as the shader declares it. `index` is the
	// Metal argument table index ([[buffer(n)]] and so on); `size` and `alignment` describe a buffer's
	// pointee type and are zero for textures and samplers.
	struct ArgumentInfo {
		BindingType type;
		size_t index = 0;
		std::string name;
		std::string typeName;
		size_t size = 0;
		size_t alignment = 0;
		std::vector<StructMemberInfo> members;
		StructMemberInfo::Access access = StructMemberInfo::Access::ReadWrite;
		bool active = true;
		/** The buffer's pointee type. Empty for old reflection producers and non-buffer arguments. */
		StructMemberInfo bufferData;
		size_t arrayLength = 1;
		bool threadgroupMemory = false;
	};

	enum class ArgumentBufferMemberKind: uint8_t {
		Texture,
		Sampler,
		Pointer,
		Data,
	};

	struct ArgumentBufferInfo;

	struct ArgumentBufferMemberInfo {
		std::string name;
		ArgumentBufferMemberKind kind = ArgumentBufferMemberKind::Data;
		size_t id = 0;
		size_t arrayLength = 1;
		size_t offset = 0;
		size_t byteSize = sizeof(uint64_t);
		TextureAccessType textureAccessType = TextureAccessType::Sample;
		bool writable = false;
		std::shared_ptr<ArgumentBufferInfo> nestedArgumentBuffer;
	};

	struct ArgumentBufferInfo {
		size_t index = 0;
		std::string name;
		size_t encodedLength = 0;
		size_t alignment = 8;
		std::vector<ArgumentBufferMemberInfo> members;
	};

	/**
	 * A function constant ([[function_constant(n)]]) of a function, which the translated module exposes
	 * as a SPIR-V specialization constant.
	 */
	struct FunctionConstantInfo {
		// Ordinals match Indium::FunctionConstantType in the reflection data.
		enum class Type { Bool, Int, UInt, Float, Short = 6, UShort = 7, Half = 8 };

		std::string name;
		Type type = Type::Int;

		/** The Metal function constant index. */
		size_t index = 0;

		/** The SpecId of the constant's value. Booleans are supplied as VkBool32. */
		uint32_t specializationID = 0;

		/** The SpecId of a VkBool32 that is true when the application provided a value. */
		uint32_t definedSpecializationID = 0;

		/**
		 * For a vector constant (float2, ushort4, ...), the SpecIds of its second and later components, each a scalar
		 * of `type`; specializationID is that of the first. Empty for a scalar.
		 */
		std::vector<uint32_t> componentSpecializationIDs;

		/** False when the function tests whether the constant was supplied before reading it. */
		bool required = true;
	};

	struct FunctionInfo {
		FunctionType type;
		PatchTopology patchTopology = PatchTopology::None;
		// Zero denotes a patch function that does not read control points.
		uint32_t patchControlPointCount = 0;
		std::optional<uint32_t> patchIDPatchLocation;
		std::optional<uint32_t> instanceIDPatchLocation;
		std::optional<uint32_t> baseInstancePatchLocation;
		/** True when this function needs render-pass tile imageblock storage. */
		bool implicitImageblock = false;
		/** True for a fragment function with [[imageblock_data]], which tile pipelines must refuse. */
		bool fragmentImageblock = false;
		struct ImageblockInfo {
			uint32_t widthSpecializationID = 0;
			uint32_t heightSpecializationID = 0;
			uint32_t wordCountSpecializationID = 0;
			size_t sampleLength = 0;
		};
		std::optional<ImageblockInfo> imageblock;
		struct TileAttachmentInfo {
			size_t attachment = 0;
			size_t textureIndex = 0;
			size_t offset = 0;
			size_t size = 0;
			std::string typeName;
			std::string name;
		};
		std::vector<TileAttachmentInfo> tileAttachments;
		std::vector<FunctionConstantInfo> functionConstants;
		std::vector<BindingInfo> bindings;
		std::vector<EmbeddedSampler> embeddedSamplers;
		std::vector<ArgumentInfo> arguments;
		std::vector<ArgumentBufferInfo> argumentBuffers;

		/**
		 * The varyings that link a vertex function to a fragment function: for a vertex function its outputs, for
		 * a fragment function its inputs. Metal links a varying with no [[user(...)]] attribute by its name and type,
		 * so the fragment function's locations have to be taken from the vertex function that it is paired with.
		 *
		 * Empty unless every varying of the function has the key Metal's compiler generates for such a member,
		 * `generated(<length><name><type>)`: a function with any other varying ([[user(locnN)]], [[user(name)]], a
		 * key of another form, a point size output) keeps its locations and is paired by position.
		 *
		 * `name` is the member's name and `type` the mangled type of that key (`Dv2_f` for float2), which only
		 * tells whether two varyings have the same type.
		 */
		struct StageInterfaceField {
			std::string name;
			std::string type;
			uint32_t location = 0;
			bool perPrimitive = false;
		};
		std::vector<StageInterfaceField> stageInterface;

		/**
		 * A threadgroup memory argument of a kernel ([[threadgroup(n)]] in MSL), which is a Workgroup array whose
		 * length is a specialization constant. It is not one of the function's bindings.
		 */
		struct ThreadgroupArgumentInfo {
			/** The Metal threadgroup memory index. */
			size_t index = 0;
			/** The SpecId of the array's length: a 32-bit unsigned integer. */
			uint32_t specializationID = 0;
			/** The size of one element of the array in bytes, as Metal lays it out. */
			size_t elementSize = 0;
		};
		std::vector<ThreadgroupArgumentInfo> threadgroupArguments;
		size_t staticThreadgroupMemoryLength = 0;

		/** For a kernel: the most threads a threadgroup may have, as the module declares it, or 0 when it declares none. */
		size_t maxTotalThreadsPerThreadgroup = 0;
		/** For an object function: the most mesh threadgroups it may emit, or 0 when no limit is declared. */
		size_t maxTotalThreadgroupsPerMeshGrid = 0;
		/** The object payload size and alignment, or zero when the function has no payload. */
		size_t payloadMemoryLength = 0;
		size_t payloadMemoryAlignment = 0;
		/** Workgroup memory added by mesh output lowering. */
		size_t meshSharedMemoryLength = 0;

		/** A kernel's grid origin and size specialization IDs, in x, y, z order. */
		std::optional<std::array<uint32_t, 6>> stageInRegionSpecializationIDs;

		/**
		 * For a kernel that skips the threads beyond a grid size: the SpecIds of the grid size, x, y and z, 32-bit
		 * unsigned integers that default to the largest value, which keeps every thread. A kernel with a
		 * threadgroup barrier has none, because all of its threads must reach the barrier.
		 */
		std::optional<std::array<uint32_t, 3>> gridSizeSpecializationIDs;

		/**
		 * For a fragment function that calls get_num_samples(): the SpecId of the sample count of the render pipeline, a
		 * 32-bit unsigned integer that defaults to 1.
		 */
		std::optional<uint32_t> numSamplesSpecializationID;

		/**
		 * The visible functions the function calls directly that its library does not have: a pipeline of the
		 * function has to link functions of these names (translateLinked). The translation of the library alone
		 * makes such a call do nothing.
		 */
		std::vector<std::string> externalFunctions;

		/**
		 * The function calls through function addresses (a function table). The translation of the library alone
		 * calls the visible functions of the library through them; a pipeline that links functions translates the
		 * function with them (translateLinked).
		 */
		bool callsThroughAddresses = false;

		/**
		 * The function reads textures or samplers through their resource IDs (gpuResourceID), as members of an
		 * argument buffer: it takes the resource heap as descriptor set `resourceHeapSet` (see ResourceHeapBinding).
		 */
		bool usesResourceHeap = false;

		/**
		 * Where the function reads the per-draw texture flags: two 128-bit vectors with one bit per Metal texture index
		 * (0 to 127), in a push constant block that the encoder writes before each draw or dispatch. The first says that
		 * no texture is bound at the index, the second that the texture bound for writing is an sRGB one, whose
		 * values the shader has to encode. Only a function that writes a float or half colour texture has the flags.
		 */
		struct TextureFlags {
			/** The byte offset and size of the push constant range of the function's stage. */
			uint32_t pushConstantOffset = 0;
			uint32_t pushConstantSize = 0;
			/** The byte offsets of the two vectors from the start of the push constants. */
			uint32_t nullMaskOffset = 0;
			uint32_t srgbWriteMaskOffset = 0;
		};
		std::optional<TextureFlags> textureFlags;

		/** A kernel can instead take the grid origin and size through a buffer address. */
		static constexpr uint32_t stageInRegionAddressOffset = 32;
		bool readsStageInRegion = false;
	};

	/**
	 * The resource heap: one descriptor set, shared by every pipeline of a device, in which a texture or sampler is
	 * named by its resource ID. A texture's or sampler's ID (MTLResourceID) holds its element of the heap in its low 32
	 * bits, which a function masks to the heap's size. Element 0 is no resource (a nil member).
	 */
	constexpr uint32_t resourceHeapSet = 2;
	enum class ResourceHeapBinding: uint32_t {
		/** VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: the view a texture is sampled through. */
		SampledImages = 0,
		/** VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: the view a texture is written (or read and written) through. */
		StorageImages = 1,
		/** VK_DESCRIPTOR_TYPE_SAMPLER: the samplers. */
		Samplers = 2,
		/** VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: the view a texture is read through by coordinates (a cube as a 2D array). */
		FetchImages = 3,
		/** VK_DESCRIPTOR_TYPE_SAMPLER: the samplers with their compare function, for depth comparisons. */
		ComparisonSamplers = 4,
	};
	/** The number of textures the heap holds; a power of two. */
	constexpr uint32_t resourceHeapTextureCount = 1u << 16;
	/** The number of samplers the heap holds; a power of two. */
	constexpr uint32_t resourceHeapSamplerCount = 1u << 12;

	struct OutputInfo {
		std::unordered_map<std::string, FunctionInfo> functionInfos;
	};

	/** The dynamic-linking information carried by a Metal library container. */
	struct LibraryInfo {
		bool dynamic = false;
		std::string installName;
		std::vector<std::string> dependencies;
		std::vector<std::string> imports;
		std::vector<std::string> exports;
	};

	/** Reads container metadata without translating its AIR modules. */
	bool inspect(const void* inputData, size_t inputSize, LibraryInfo& info, std::string* errorMessage = nullptr);

	/**
	 * Identifies this build of the translator: its sources and flags, the LLVM it was built against and the
	 * LLVM it loaded (after init()). Two builds with the same id translate the same AIR to the same SPIR-V, so
	 * it is what a cache of translations is keyed by.
	 */
	std::string translatorId();

	/**
	 * The value a function table entry holds for the visible function `name` of a library. The translation of
	 * a call through a function table (Metal's visible_function_table, or any call through a function address)
	 * compares the address it calls with this value for each visible function of the library whose type is the
	 * call's, so it is what a table entry has to be set to for the function (MTLFunctionHandle). Never 0, which
	 * names no function.
	 */
	uint64_t visibleFunctionAddress(const std::string& name);

	/**
	 * @returns A pointer allocated with `malloc`, or `nullptr` if translation failed, with the reason in `errorMessage`.
	 */
	void* translate(const void* inputData, size_t inputSize, size_t& outputSize, OutputInfo& outputInfo,
		std::string* errorMessage = nullptr);
	void* translate(const void* inputData, size_t inputSize, size_t& outputSize, OutputInfo& outputInfo,
		std::string* errorMessage, const TranslationLimits* limits);

	/** Translates one library entry with the library's own visible functions. */
	void* translateEntry(const void* inputData, size_t inputSize, const std::string& entry,
		size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage = nullptr);

	/** A visible function a pipeline links: the function `name` of the library in `libraryData`. */
	struct LinkedFunction {
		const void* libraryData = nullptr;
		size_t librarySize = 0;
		std::string name;
		/** Dynamic-library exports are direct calls, not function-table candidates. */
		bool dynamicExport = false;
		/** A stitched graph is supplied as LLVM bitcode. */
		bool stitchedBitcode = false;
	};

	/**
	 * Translates the entry function `entry` of the library alone, as a pipeline that links the visible functions
	 * `linked` runs it: a direct call of a visible function calls the linked function of its name (or the library's
	 * own), and a call through a function address calls the linked function whose function table value
	 * (visibleFunctionAddress) the address is. The output has the one entry point.
	 *
	 * @returns A pointer allocated with `malloc`, or `nullptr` if translation failed, with the reason in `errorMessage`.
	 */
	void* translateLinked(const void* inputData, size_t inputSize, const std::string& entry,
		const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo,
		std::string* errorMessage = nullptr);
	void* translateLinked(const void* inputData, size_t inputSize, const std::string& entry,
		const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo,
		std::string* errorMessage, const TranslationLimits* limits);
};
