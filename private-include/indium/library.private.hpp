#pragma once

#include <iridium/iridium.hpp>
#include <iridium/function-stitching.hpp>

#include <algorithm>
#include <array>
#include <optional>

#include <indium/library.hpp>

#include <vulkan/vulkan.h>

#include <map>
#include <set>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <tuple>
#include <vector>

#include <indium/types.hpp>
#include <indium/sha256.private.hpp>

namespace Indium {
	enum class StageIOFeature: uint32_t {
		StencilExport = 1 << 0,
		Layer = 1 << 1,
		ViewportIndex = 1 << 2,
		ClipDistance = 1 << 3,
		SampleRateShading = 1 << 4,
		PrimitiveId = 1 << 5,
		DrawParameters = 1 << 6,
		PostDepthCoverage = 1 << 7,
		Barycentric = 1 << 8,
		PixelInterlock = 1 << 9,
		SampleInterlock = 1 << 10,
	};

	inline uint32_t stageIOFeatureBit(StageIOFeature feature) {
		return static_cast<uint32_t>(feature);
	}

	bool spirvWithoutStageIOFeature(std::vector<uint32_t>& words, StageIOFeature feature,
		std::unordered_set<std::string>& functions);
	uint32_t spirvDeclaredStageIOFeatures(const uint32_t* words, size_t wordCount);
	bool spirvStageIOFeatureFunctions(const uint32_t* words, size_t wordCount, StageIOFeature feature,
		std::unordered_set<std::string>& functions);

	/**
	 * A range a color output of a fragment function is clamped to before it reaches the attachment's blending, per component.
	 * `location` is the output's Location, which is the index of the color attachment.
	 */
	struct OutputClamp {
		uint32_t location;
		std::array<float, 4> low;
		std::array<float, 4> high;
		/**
		 * The attachment is an A8Unorm texture stored as R8 (a device without VK_FORMAT_A8_UNORM_KHR): the output's alpha is
		 * the byte that has to be stored, so it is moved into the red component, the only one R8 has. `low` and `high` are
		 * not used.
		 */
		bool alphaToRed = false;
	};

	class PrivateLibrary;
	class PrivateDevice;
	class SamplerState;
	class Texture;

	/** The image type a module declares for a texture: the Dim operand of its OpTypeImage, and whether it is arrayed and multisampled. */
	struct ImageShape {
		uint32_t dim = 0;
		bool arrayed = false;
		bool multisampled = false;
	};

	/** The Vulkan descriptor type a texture binding is written as. */
	inline VkDescriptorType textureDescriptorType(const BindingDescriptor& binding) {
		bool storage = binding.textureAccessType != TextureAccessType::Sample && binding.textureAccessType != TextureAccessType::Fetch;
		if (binding.texelBuffer) {
			return storage ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
		}
		return storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	};

	/** The binding that stands for a Texture member of an argument buffer, for the code that binds textures. */
	inline BindingDescriptor bindingOfMember(const ArgumentBufferMember& member) {
		BindingDescriptor binding;
		binding.type = member.kind == ArgumentBufferMemberKind::Sampler ? BindingType::Sampler : BindingType::Texture;
		binding.internalIndex = member.internalIndex;
		binding.textureAccessType = member.textureAccessType;
		binding.texelBuffer = member.texelBuffer;
		return binding;
	}

	struct FunctionInfo {
		FunctionType functionType;
		PatchType patchType = PatchType::None;
		uint32_t patchControlPointCount = 0;
		std::optional<uint32_t> patchIDPatchLocation;
		std::optional<uint32_t> instanceIDPatchLocation;
		std::optional<uint32_t> baseInstancePatchLocation;
		// note that these bindings use the same set of indices between different resource types (e.g. stage-ins, buffers, and textures)
		// like Vulkan does whereas Metal uses per-resource-type indexing.
		// the Metal-to-SPIR-V translator should output code that follows this indexing scheme.
		// in this indexing scheme, all buffers are bound first, followed by stage-ins, followed by textures, followed by samplers.
		std::vector<BindingDescriptor> bindings;
		std::vector<EmbeddedSamplerDescriptor> embeddedSamplers;
		std::vector<std::shared_ptr<SamplerState>> embeddedSamplerStates;
		// The image type the module declares at each texture binding, by internalIndex (see textureFitsBinding). Only
		// known for a module whose entry points list their resources (SPIR-V 1.4 and later).
		std::unordered_map<size_t, ImageShape> imageShapes;
		std::unordered_set<size_t> atomic64ImageBindings;
		std::unordered_set<size_t> lodQuerySamplerBindings;
		bool lodQuerySamplerUnavailable = false;
		bool usesExplicitInterpolation = false;
		std::vector<ArgumentInfo> arguments;
		std::vector<ArgumentBufferInfo> argumentBuffers;
		std::vector<FunctionConstantInfo> functionConstants;
		// see FunctionReflection::stageInterface
		std::vector<StageInterfaceField> stageInterface;
		// see FunctionReflection::gridSizeSpecializationIDs
		std::optional<std::array<uint32_t, 3>> gridSizeSpecializationIDs;
		// see FunctionReflection::numSamplesSpecializationID
		std::optional<uint32_t> numSamplesSpecializationID;
		std::optional<FunctionReflection::ImageblockInfo> imageblock;
		bool implicitImageblock = false;
		bool fragmentImageblock = false;
		std::vector<FunctionReflection::TileAttachmentInfo> tileAttachments;
		// see FunctionReflection::textureFlags
		std::optional<FunctionReflection::TextureFlags> textureFlags;
		// see FunctionReflection::threadgroupArguments
		std::vector<ThreadgroupArgumentInfo> threadgroupArguments;
		size_t staticThreadgroupMemoryLength = 0;
		// see FunctionReflection::maxTotalThreadsPerThreadgroup
		size_t maxTotalThreadsPerThreadgroup = 0;
		size_t maxTotalThreadgroupsPerMeshGrid = 0;
		size_t payloadMemoryLength = 0;
		size_t payloadMemoryAlignment = 0;
		size_t meshSharedMemoryLength = 0;
		// The internalIndex of each sampler binding the function samples a depth comparison through (sample_compare,
		// gather_compare). PrivateLibrary works these out from the module; only these are bound with the sampler
		// state's compare function enabled (PrivateSamplerState::comparisonSampler). A sampler the function also
		// reads through without comparing is bound as one all the same, since one descriptor cannot be both, and
		// what those reads return is then undefined in Vulkan.
		std::set<size_t> comparisonSamplerBindings;
		// Set when PrivateLibrary could not follow every comparison of the function back to its sampler. Each sampler
		// state whose compare function is not Never is then bound as its comparison sampler, at every binding.
		bool comparisonSamplersUntraced = false;
		// The function writes the stencil reference ([[stencil]]) and the device cannot: it has no
		// VK_EXT_shader_stencil_export. A render pipeline with it as its fragment function is refused.
		bool writesStencilUnsupported = false;
		// Stage interface capabilities used by this entry point, and the subset the device cannot enable.
		uint32_t stageIOFeatures = 0;
		uint32_t unsupportedStageIOFeatures = 0;
		/** Why this device cannot create a pipeline for the function's resource arrays. */
		std::string resourceArrayUnavailableReason;
		// the kernel reads the stage-in region through an address supplied at dispatch
		bool readsStageInRegion = false;
		// see Iridium::FunctionInfo::externalFunctions and callsThroughAddresses: what a pipeline of the function has to link
		std::vector<std::string> externalFunctions;
		bool callsThroughAddresses = false;
		// see Iridium::FunctionInfo::usesResourceHeap: the function reads textures or samplers through their resource IDs
		bool usesResourceHeap = false;
	};

	/** How many descriptors of each class a function's descriptor set has; a texel buffer counts with the images of its access. */
	struct DescriptorTotals {
		size_t sampledImages = 0;
		size_t samplers = 0;
		size_t storageImages = 0;

		DescriptorTotals& operator+=(const DescriptorTotals& other) {
			sampledImages += other.sampledImages;
			samplers += other.samplers;
			storageImages += other.storageImages;
			return *this;
		}
	};

	inline DescriptorTotals descriptorTotals(const FunctionInfo& info) {
		DescriptorTotals totals;
		const auto add = [&](const BindingDescriptor& binding, size_t count) {
			if (binding.type == BindingType::Sampler) {
				totals.samplers += count;
			} else if (textureDescriptorType(binding) == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || textureDescriptorType(binding) == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
				totals.storageImages += count;
			} else {
				totals.sampledImages += count;
			}
		};
		for (const auto& binding: info.bindings) {
			if (binding.type == BindingType::Texture || binding.type == BindingType::Sampler) {
				add(binding, static_cast<size_t>(binding.arraySize) * binding.arrayLength);
			}
		}
		for (const auto& argumentBuffer: info.argumentBuffers) {
			if (info.usesResourceHeap || !argumentBuffer.membersHaveBindings) {
				continue;
			}
			for (const auto& member: argumentBuffer.members) {
				if (member.kind == ArgumentBufferMemberKind::Texture || member.kind == ArgumentBufferMemberKind::Sampler) {
					add(bindingOfMember(member), member.arrayLength);
				}
			}
		}
		return totals;
	}

	/** Whether an argument of the function, or a member of its argument buffers, is an array of textures or samplers. */
	inline bool hasResourceArrays(const FunctionInfo& info) {
		for (const auto& binding: info.bindings) {
			if (binding.resourceArray || binding.arrayLength > 1) {
				return true;
			}
		}
		for (const auto& argumentBuffer: info.argumentBuffers) {
			if (info.usesResourceHeap || !argumentBuffer.membersHaveBindings) {
				continue;
			}
			for (const auto& member: argumentBuffer.members) {
				if ((member.kind == ArgumentBufferMemberKind::Texture || member.kind == ArgumentBufferMemberKind::Sampler) && member.arrayLength > 1) {
					return true;
				}
			}
		}
		return false;
	}

	/**
	 * Why the descriptors of `totals`, which all the descriptor sets of one pipeline layout have, exceed what a
	 * device allows in a set (empty if they do not): the limits that apply to the whole layout.
	 */
	inline std::string exceedsDescriptorSetLimits(const VkPhysicalDeviceLimits& limits, const DescriptorTotals& totals, const std::string& what) {
		const struct { size_t count; uint32_t limit; const char* kind; const char* limitName; } checks[] = {
			{ totals.sampledImages, limits.maxDescriptorSetSampledImages, "sampled images", "maxDescriptorSetSampledImages" },
			{ totals.samplers, limits.maxDescriptorSetSamplers, "samplers", "maxDescriptorSetSamplers" },
			{ totals.storageImages, limits.maxDescriptorSetStorageImages, "storage images", "maxDescriptorSetStorageImages" },
		};
		for (const auto& check: checks) {
			if (check.count > check.limit) {
				return what + " has " + std::to_string(check.count) + " " + check.kind + " in its descriptor sets, and the device allows " + std::to_string(check.limit) + " per pipeline layout (" + check.limitName + ")";
			}
		}
		return {};
	}

	/**
	 * The number of members of the address block of a function: the uniform buffer at descriptor binding 0 that holds
	 * the addresses of its buffers and of the pointer members of its argument buffers. 0 when it has none.
	 */
	inline size_t addressBlockSize(const FunctionInfo& info) {
		size_t size = 0;
		size_t ordinal = 0;
		for (const auto& binding: info.bindings) {
			if (binding.type == BindingType::Buffer) {
				size = std::max(size, binding.addressBlockMember.value_or(ordinal) + 1);
				++ordinal;
			}
		}
		for (const auto& argumentBuffer: info.argumentBuffers) {
			for (const auto& member: argumentBuffer.members) {
				if (member.kind == ArgumentBufferMemberKind::Pointer && member.addressBlockMember) {
					size = std::max(size, *member.addressBlockMember + 1);
				}
			}
		}
		return size;
	}

	/**
	 * Rewrites a module that declares the StencilExportEXT capability for a device without VK_EXT_shader_stencil_export,
	 * which may not be given such a module at all: the capability, the extension, the StencilRefReplacingEXT execution
	 * modes and the stencil reference variables' decorations are removed, and the variables become private variables,
	 * which the functions that write them still may but which go nowhere. The names of the entry points that
	 * use such a variable are added to `writers`, as they cannot be what they are on this device.
	 *
	 * Returns false and leaves `words` as they are for a module that does not declare the capability, or one whose
	 * stencil reference this cannot make private: a member of an output block, or a variable that a function uses other
	 * than by loading, storing or copying memory (such as through an access chain). Such a module is given to the
	 * device as it is, as it was before this rewrite existed.
	 */
	bool spirvWithoutStencilExport(std::vector<uint32_t>& words, std::unordered_set<std::string>& writers);

	/**
	 * The floating-point widths for which a module's entry points carry the SignedZeroInfNanPreserve execution mode
	 * (OpExecutionMode, SPV_KHR_float_controls), as a set of SignedZeroInfNanPreserveWidth bits. Vulkan allows a pipeline
	 * of such an entry point only where the device reports shaderSignedZeroInfNanPreserveFloat16, ...32 or ...64 for that
	 * width (VUID-RuntimeSpirv-shaderSignedZeroInfNanPreserveFloat16-06293, ...32-06294 and ...64-06295). A module that
	 * has no such execution mode, as every module Iridium translates, gives 0. The scan stops at an instruction
	 * whose length is wrong; Vulkan rejects such a module itself.
	 */
	enum SignedZeroInfNanPreserveWidth: uint32_t {
		SignedZeroInfNanPreserve16 = 1 << 0,
		SignedZeroInfNanPreserve32 = 1 << 1,
		SignedZeroInfNanPreserve64 = 1 << 2,
	};
	uint32_t spirvSignedZeroInfNanPreserveWidths(const uint32_t* words, size_t wordCount);

	/**
	 * Why a module of `words` cannot be a library on a device that supports the SignedZeroInfNanPreserveWidth bits of
	 * `supported`: empty if the device supports every width the module asks for, otherwise the reason.
	 */
	std::string unsupportedSignedZeroInfNanPreserve(const uint32_t* words, size_t wordCount, uint32_t supported);

	/**
	 * Rewrites the fragment entry point `entry` in `words` to wrap it and apply `clamps` to the primary
	 * color outputs (`Index` 0, or undecorated `Index`) before returning. Secondary dual-source blend outputs
	 * (`Index != 0`) are not attachment writes and are left untouched. Returns false if the module cannot be parsed.
	 */
	bool clampFragmentOutputs(std::vector<uint32_t>& words, const std::string& entry, const std::vector<OutputClamp>& clamps);

	/**
	 * Makes the fragment function `entry` of a SPIR-V module read its input attachments from a multisampled pass: the
	 * subpass images become multisampled ones and each read is of the sample the function runs for (SampleId, whose use
	 * makes the function run for each sample). The other entry points of the module are removed. Returns false for a
	 * module this cannot rewrite.
	 */
	bool multisampleInputAttachments(std::vector<uint32_t>& words, const std::string& entry);

	/**
	 * Whether `texture` can be what the function reads or writes at the texture binding `binding`. Metal lets several
	 * arguments of a function take one texture index when function constants leave at most one of them in it (such as a
	 * texture2d and a texture3d at texture(0), only one of which a specialization has); the module has a binding for each.
	 * A texture whose type is not the image type a binding declares cannot be that binding's argument, so it is not
	 * bound there: Vulkan does not allow an image view at a binding of another image type.
	 * True where the image type of the binding is not known.
	 */
	bool textureFitsBinding(const FunctionInfo& info, const BindingDescriptor& binding, const Texture& texture);

	class PrivateFunction: public Function {
	public:
		PrivateFunction(std::shared_ptr<PrivateLibrary> library, const std::string& name, const FunctionInfo& functionInfo);

		virtual std::shared_ptr<Device> device() override;
		virtual FunctionType functionType() const override;
		virtual const std::vector<ArgumentInfo>& argumentInfo() const override;
		virtual const std::vector<FunctionConstantInfo>& functionConstants() const override;
		virtual const std::vector<ArgumentBufferInfo>& argumentBuffers() const override;
		virtual std::shared_ptr<ArgumentEncoder> newArgumentEncoder(size_t bufferIndex) override;

		/**
		 * Gives the function the values of its function constants. Every declared constant gets its
		 * value (zero when it was given none) and its defined flag.
		 *
		 * @returns false, with `errorMessage` set, if a value names no constant or has the wrong type.
		 */
		bool specialize(const FunctionConstantValues& values, std::string& errorMessage);

		/** Gives the function the specialization constants of `other`, a translation of the same function. */
		void copySpecialization(const PrivateFunction& other);

		/**
		 * The specialization constants to create a pipeline stage with, or nullptr when the function
		 * declares none. Valid for the lifetime of the function.
		 */
		const VkSpecializationInfo* specializationInfo() const;

		INDIUM_PROPERTY_READONLY_OBJECT(PrivateDevice, p, P,rivateDevice);

		INDIUM_PROPERTY_OBJECT(PrivateLibrary, l, L,ibrary);
		INDIUM_PROPERTY_READONLY(const FunctionInfo&, f, F,unctionInfo);

	private:
		void addSpecialization(uint32_t id, FunctionConstantType type, uint64_t bits);

		std::vector<VkSpecializationMapEntry> _specializationEntries;
		std::vector<uint32_t> _specializationData;
		VkSpecializationInfo _specializationInfo {};
	};

	class PrivateLibrary: public Library, public std::enable_shared_from_this<PrivateLibrary> {
	public:
		using FunctionInfoMap = std::unordered_map<std::string, FunctionInfo>;

	private:
		FunctionInfoMap _functionInfos;
		Sha256Digest _moduleDigest {};

	public:
		/**
		 * @param data A buffer containing the SPIR-V bytecode for the library.
		 * @param functionInfos A map containing function information for each function in the library, keyed by function name.
		 */
		PrivateLibrary(std::shared_ptr<PrivateDevice> device, const char* data, size_t dataLength,
			FunctionInfoMap functionInfos,
			std::unordered_map<std::string, std::vector<uint32_t>> entryPointWords = {}, bool metalTextureLodQueries = false);
		~PrivateLibrary();

		virtual std::shared_ptr<Function> newFunction(const std::string& name) override;
		virtual std::shared_ptr<Function> newFunction(const std::string& name, const FunctionConstantValues& values, std::string* errorMessage = nullptr) override;
		virtual std::shared_ptr<Device> device() override;
		virtual std::vector<std::string> functionNames() const override;
		virtual bool isDynamic() const override { return _metalLibraryInfo.dynamic; }
		virtual const std::string& installName() const override { return _metalLibraryInfo.installName; }
		virtual const std::vector<std::string>& dynamicDependencies() const override { return _metalLibraryInfo.dependencies; }
		virtual const std::vector<std::string>& importedFunctions() const override { return _metalLibraryInfo.imports; }
		virtual const std::vector<std::string>& exportedFunctions() const override { return _metalLibraryInfo.exports; }
		void setMetalLibraryInfo(Iridium::LibraryInfo info) { _metalLibraryInfo = std::move(info); }

		/** The hash of the module's code. */
		const Sha256Digest& moduleDigest(const std::string& entry) const;

		INDIUM_PROPERTY_READONLY_OBJECT(PrivateDevice, p, P,rivateDevice);

		INDIUM_PROPERTY(VkShaderModule, s, S,haderModule) = VK_NULL_HANDLE;

public:
		/**
		 * The module to use for the fragment function `entry` of this library in a pipeline whose vertex
		 * function returns `vertexOutputs`: the library's own module when the fragment function's inputs
		 * already are at the Locations of the outputs with their names, and otherwise a copy of the module
		 * in which they are. Lives as long as the library. Returns VK_NULL_HANDLE if the copy cannot be made.
		 */
		VkShaderModule fragmentModuleLinkedTo(const std::string& entry, const std::vector<StageInterfaceField>& vertexOutputs,
			const std::vector<OutputClamp>& clamps = {}, bool multisampleInputs = false, uint32_t ownSet = 1,
			uint32_t heapSet = Iridium::resourceHeapSet, std::vector<uint32_t>* linkedWords = nullptr);

		/** An object or mesh module with its descriptor sets placed for a mesh render pipeline. */
		VkShaderModule meshPipelineEntryModule(const std::string& entry, uint32_t ownSet, uint32_t heapSet);

		/** The module for an entry point, or the shared module of a combined library. */
		VkShaderModule entryPointModule(const std::string& entry);

		/** A copy of a tessellation-evaluation module with this pipeline's spacing and winding modes. */
		VkShaderModule tessellationEvaluationModule(const std::string& entry,
			TessellationPartitionMode partitionMode, Winding winding);

		/**
		 * The AIR library (the Metal library's bytes) this library was translated from, kept when a pipeline may have to
		 * translate one of its functions again with linked functions (see FunctionInfo::externalFunctions); otherwise null.
		 */
		const std::shared_ptr<const std::vector<uint8_t>>& air() const { return _air; }
		void setAir(std::shared_ptr<const std::vector<uint8_t>> air) { _air = std::move(air); }

		const Iridium::StitchedAIR& stitchedAir() const { return _stitchedAir; }
		void setStitchedAir(Iridium::StitchedAIR air) { _stitchedAir = std::move(air); }

		/** The SPIR-V OpCapability operands declared by this library's module. */
		const std::set<uint32_t>& capabilities(const std::string& entry) const;
		const std::vector<uint32_t>& words(const std::string& entry) const;
		void requireShaderFeatures(const std::string& entry, VkShaderStageFlagBits stage) const;

	private:
		// The shared module's words, kept when a graphics pipeline may rewrite them.
		std::vector<uint32_t> _words;
		std::unordered_map<std::string, std::vector<uint32_t>> _entryPointWords;
		struct EntryModuleInfo {
			Sha256Digest digest;
			std::set<uint32_t> capabilities;
			std::string missingFeature;
		};
		std::unordered_map<std::string, EntryModuleInfo> _entryPointModuleInfo;
		std::mutex _linkedMutex;
		std::map<std::pair<std::string, std::vector<uint32_t>>, VkShaderModule> _linkedModules;
		std::map<std::tuple<std::string, TessellationPartitionMode, Winding>, VkShaderModule> _tessellationModules;
		std::set<uint32_t> _capabilities;
		std::string _missingModuleFeature;
		const char* missingShaderMemoryFeature(const std::string& entry) const;
		std::map<std::pair<uint32_t, std::string>, VkSubgroupFeatureFlags> _subgroupOperations;
		std::shared_ptr<const std::vector<uint8_t>> _air;
		Iridium::StitchedAIR _stitchedAir;
		Iridium::LibraryInfo _metalLibraryInfo;
	};

	bool rewritePerspectivePullInterpolation(std::vector<uint32_t>& vertexWords, const std::string& vertexEntry,
		std::vector<uint32_t>& fragmentWords, const std::string& fragmentEntry, uint32_t maxLocations);
	void rewriteMetalLodQueries(std::vector<uint32_t>& words, PrivateLibrary::FunctionInfoMap& functions);

	/** The functions of a library Iridium translated, as indium describes them. */
	PrivateLibrary::FunctionInfoMap functionInfosFromTranslation(const Iridium::OutputInfo& outputInfo);
};
