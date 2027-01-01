#include <indium/device.private.hpp>
#include <indium/counter.private.hpp>
#include <ctime>
#include <indium/memory-type.private.hpp>
#include <indium/device-order.private.hpp>

#include <cctype>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <indium/instance.private.hpp>
#include <indium/command-queue.private.hpp>
#include <indium/render-pipeline.private.hpp>
#include <indium/tile-render-pipeline.private.hpp>
#include <indium/buffer.private.hpp>
#include <indium/library.private.hpp>
#include <indium/sampler.private.hpp>
#include <indium/argument-encoder.private.hpp>
#include <indium/texture.private.hpp>
#include <indium/depth-stencil.private.hpp>
#include <indium/sparse-tile.private.hpp>
#include <indium/event.private.hpp>
#include <indium/compute-pipeline.private.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/translation-store.private.hpp>
#include <indium/translation-cache.private.hpp>
#include <indium/spirv-scan.private.hpp>
#include <indium/command-timestamps.private.hpp>
#include <iridium/stage-in-region.private.hpp>

#include <iridium/iridium.hpp>

#include <set>
#include <stdexcept>
#include <thread>
#include <unordered_set>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <unistd.h>

namespace {
	/**
	 * One of the fields of an EmbeddedSamplerDescriptor that holds an
	 * enumeration, with the last value that enumeration allows.
	 */
	struct SamplerEnum {
		const char* field;
		size_t value;
		size_t maximum;
	};

	Indium::ArgumentInfo argumentInfoFromIridium(const Iridium::ArgumentInfo& argument) {
		using InMember = Iridium::StructMemberInfo;
		using OutMember = Indium::ArgumentMemberInfo;
		std::function<OutMember(const InMember&)> copyMember = [&](const InMember& member) {
			OutMember result;
			result.offset = member.offset;
			result.typeName = member.typeName;
			result.name = member.name;
			result.kind = static_cast<OutMember::Kind>(member.kind);
			result.size = member.size;
			result.alignment = member.alignment;
			result.arrayLength = member.arrayLength;
			result.stride = member.stride;
			result.argumentIndex = member.argumentIndex;
			result.argumentIndexStride = member.argumentIndexStride;
			result.access = static_cast<OutMember::Access>(member.access);
			result.argumentBuffer = member.argumentBuffer;
			for (const auto& child: member.children) {
				result.children.push_back(copyMember(child));
			}
			return result;
		};
		Indium::ArgumentInfo result;
		if (argument.threadgroupMemory) {
			result.kind = Indium::ArgumentKind::ThreadgroupMemory;
		} else switch (argument.type) {
			case Iridium::BindingType::Texture: result.kind = Indium::ArgumentKind::Texture; break;
			case Iridium::BindingType::Sampler: result.kind = Indium::ArgumentKind::Sampler; break;
			case Iridium::BindingType::VertexInput: result.kind = Indium::ArgumentKind::VertexInput; break;
			default: result.kind = Indium::ArgumentKind::Buffer; break;
		}
		result.index = argument.index;
		result.arrayLength = argument.arrayLength;
		result.name = argument.name;
		result.typeName = argument.typeName;
		result.size = argument.size;
		result.alignment = argument.alignment;
		for (const auto& member: argument.members) {
			result.members.push_back(copyMember(member));
		}
		result.access = static_cast<OutMember::Access>(argument.access);
		result.active = argument.active;
		result.bufferData = copyMember(argument.bufferData);
		return result;
	}

	Indium::ArgumentBufferInfo argumentBufferInfoFromIridium(const Iridium::ArgumentBufferInfo& source) {
		static_assert(static_cast<uint8_t>(Iridium::ArgumentBufferMemberKind::Texture)
			== static_cast<uint8_t>(Indium::ArgumentBufferMemberKind::Texture));
		static_assert(static_cast<uint8_t>(Iridium::ArgumentBufferMemberKind::Sampler)
			== static_cast<uint8_t>(Indium::ArgumentBufferMemberKind::Sampler));
		static_assert(static_cast<uint8_t>(Iridium::ArgumentBufferMemberKind::Pointer)
			== static_cast<uint8_t>(Indium::ArgumentBufferMemberKind::Pointer));
		static_assert(static_cast<uint8_t>(Iridium::ArgumentBufferMemberKind::Data)
			== static_cast<uint8_t>(Indium::ArgumentBufferMemberKind::Data));
		static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::Sample)
			== static_cast<uint8_t>(Indium::TextureAccessType::Sample));
		static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::Fetch)
			== static_cast<uint8_t>(Indium::TextureAccessType::Fetch));
		Indium::ArgumentBufferInfo result;
		result.index = source.index;
		result.name = source.name;
		result.encodedLength = source.encodedLength;
		result.alignment = source.alignment;
		result.readsMemory = true;
		result.membersHaveBindings = false;
		for (const auto& sourceMember: source.members) {
			Indium::ArgumentBufferMember member;
			member.name = sourceMember.name;
			member.kind = static_cast<Indium::ArgumentBufferMemberKind>(sourceMember.kind);
			member.id = sourceMember.id;
			member.arrayLength = sourceMember.arrayLength;
			member.offset = sourceMember.offset;
			member.byteSize = sourceMember.byteSize;
			member.textureAccessType = static_cast<Indium::TextureAccessType>(sourceMember.textureAccessType);
			member.writable = sourceMember.writable;
			if (sourceMember.nestedArgumentBuffer) {
				member.nestedArgumentBuffer = std::make_shared<Indium::ArgumentBufferInfo>(
					argumentBufferInfoFromIridium(*sourceMember.nestedArgumentBuffer));
			}
			result.members.push_back(std::move(member));
		}
		return result;
	}

	/**
	 * Why the device cannot bind the arrays of textures and samplers the function's argument buffers have (each is
	 * one descriptor binding with a descriptor count), or an empty string when it can, or when there are none.
	 * An array needs the partially bound feature (an app encodes only the ids it uses), the dynamic indexing
	 * feature of its descriptor type, the non-uniform indexing features of the capabilities the module declares,
	 * and room for its descriptors, and those of the function's other bindings, in the device's per-stage and
	 * per-set limits.
	 */
	std::string unsupportedResourceArrays(const Indium::PrivateDevice& device, const Indium::FunctionInfo& function, const std::string& name, const Indium::SpirvScan& scan) {
		using Feature = Indium::PrivateDevice::Feature;
		using Kind = Indium::ArgumentBufferMemberKind;
		using Indium::BindingType;

		if (!Indium::hasResourceArrays(function)) {
			return {};
		}

		const auto totals = Indium::descriptorTotals(function);
		std::string reason;
		const auto require = [&](Feature feature, const char* featureName, const std::string& what) {
			if (reason.empty() && !(device.features() & feature)) {
				reason = "function '" + name + "' has " + what + ", which needs the device feature " + featureName + ", and the device does not have it";
			}
		};

		bool textureArrays = false;
		for (const auto& binding: function.bindings) {
			if (binding.resourceArray || binding.arrayLength > 1) {
				textureArrays = textureArrays || binding.type == BindingType::Texture;
				require(Feature::PartiallyBoundDescriptors, "descriptorBindingPartiallyBound",
					"an array of " + std::to_string(binding.arrayLength) + (binding.type == BindingType::Sampler ? " samplers" : " textures") + " at index " + std::to_string(binding.index));
			}
		}
		for (const auto& argumentBuffer: function.argumentBuffers) {
			for (const auto& member: argumentBuffer.members) {
				if (member.kind == Kind::Pointer || member.kind == Kind::Data || member.arrayLength == 1) {
					continue;
				}
				textureArrays = textureArrays || member.kind == Kind::Texture;
				require(Feature::PartiallyBoundDescriptors, "descriptorBindingPartiallyBound",
					"the array '" + member.name + "' of " + std::to_string(member.arrayLength) + (member.kind == Kind::Sampler ? " samplers" : " textures"));
			}
		}
		// the elements the app did not encode (or all of them, for an argument buffer whose bytes were copied) are empty descriptors
		if (textureArrays && reason.empty() && !device.nullDescriptorEnabled()) {
			reason = "function '" + name + "' has an array of textures, which needs the device feature nullDescriptor (VK_EXT_robustness2) so that the elements the app did not encode are empty, and the device does not have it";
		}

		// the capabilities of the module say which kinds of dynamic and non-uniform indexing it does
		const std::string module = "an array in the module of function '" + name + "'";
		const struct { uint32_t capability; Feature feature; const char* name; } indexing[] = {
			{ 29, Feature::DynamicSampledImageArrays, "shaderSampledImageArrayDynamicIndexing" },
			{ 31, Feature::DynamicStorageImageArrays, "shaderStorageImageArrayDynamicIndexing" },
			{ 5304, Feature::DynamicUniformTexelBufferArrays, "shaderUniformTexelBufferArrayDynamicIndexing" },
			{ 5305, Feature::DynamicStorageTexelBufferArrays, "shaderStorageTexelBufferArrayDynamicIndexing" },
			{ 5307, Feature::NonUniformSampledImageArrays, "shaderSampledImageArrayNonUniformIndexing" },
			{ 5309, Feature::NonUniformStorageImageArrays, "shaderStorageImageArrayNonUniformIndexing" },
			{ 5311, Feature::NonUniformUniformTexelBufferArrays, "shaderUniformTexelBufferArrayNonUniformIndexing" },
			{ 5312, Feature::NonUniformStorageTexelBufferArrays, "shaderStorageTexelBufferArrayNonUniformIndexing" },
		};
		for (const auto& entry: indexing) {
			if (scan.capabilities.count(entry.capability)) {
				require(entry.feature, entry.name, module);
			}
		}
		if (!reason.empty()) {
			return reason;
		}

		const auto& limits = device.properties().limits;
		const struct { size_t count; const char* what; uint32_t perStage; const char* perStageName; } checks[] = {
			{ totals.sampledImages, "sampled images", limits.maxPerStageDescriptorSampledImages, "maxPerStageDescriptorSampledImages" },
			{ totals.samplers, "samplers", limits.maxPerStageDescriptorSamplers, "maxPerStageDescriptorSamplers" },
			{ totals.storageImages, "storage images", limits.maxPerStageDescriptorStorageImages, "maxPerStageDescriptorStorageImages" },
		};
		for (const auto& check: checks) {
			if (check.count > check.perStage) {
				return "function '" + name + "' has " + std::to_string(check.count) + " " + check.what + " in its descriptor set, and the device allows " + std::to_string(check.perStage) + " per stage (" + check.perStageName + ")";
			}
		}
		return Indium::exceedsDescriptorSetLimits(limits, totals, "function '" + name + "'");
	}

	/**
	 * Iridium's reflection, in the terms every other producer's reflection
	 * arrives in, so that the two entry points to newLibrary() agree on what a
	 * module's functions are described with and only one of them is Iridium's.
	 *
	 * Not checked. Iridium is the translator indium is built against, and it has
	 * always been trusted, so this stays a translation and gives the path that
	 * is verified on hardware no new way to fail.
	 */
	Indium::PrivateLibrary::FunctionInfoMap functionInfosFromIridium(const Iridium::OutputInfo& outputInfo) {
		Indium::PrivateLibrary::FunctionInfoMap functionInfos;

		for (const auto& [name, info]: outputInfo.functionInfos) {
			auto& functionInfo = functionInfos[name];

			switch (info.type) {
				case Iridium::FunctionType::Fragment:
					functionInfo.functionType = Indium::FunctionType::Fragment;
					break;
				case Iridium::FunctionType::Vertex:
					functionInfo.functionType = Indium::FunctionType::Vertex;
					break;
				case Iridium::FunctionType::PostTessellationVertex:
					functionInfo.functionType = Indium::FunctionType::PostTessellationVertex;
					break;
				case Iridium::FunctionType::Kernel:
					functionInfo.functionType = Indium::FunctionType::Kernel;
					break;
				case Iridium::FunctionType::Visible:
					functionInfo.functionType = Indium::FunctionType::Visible;
					break;
				case Iridium::FunctionType::Mesh:
					functionInfo.functionType = Indium::FunctionType::Mesh;
					break;
				case Iridium::FunctionType::Object:
					functionInfo.functionType = Indium::FunctionType::Object;
					break;
			}
			functionInfo.patchType = static_cast<Indium::PatchType>(info.patchTopology);
			functionInfo.patchControlPointCount = info.patchControlPointCount;
			functionInfo.patchIDPatchLocation = info.patchIDPatchLocation;
			functionInfo.instanceIDPatchLocation = info.instanceIDPatchLocation;
			functionInfo.baseInstancePatchLocation = info.baseInstancePatchLocation;

			functionInfo.externalFunctions = info.externalFunctions;
			functionInfo.callsThroughAddresses = info.callsThroughAddresses;
			functionInfo.usesResourceHeap = info.usesResourceHeap;
			functionInfo.implicitImageblock = info.implicitImageblock;
			functionInfo.fragmentImageblock = info.fragmentImageblock;
			for (const auto& attachment: info.tileAttachments) {
				functionInfo.tileAttachments.push_back(Indium::FunctionReflection::TileAttachmentInfo {
					attachment.attachment, attachment.textureIndex, attachment.offset, attachment.size,
					attachment.typeName, attachment.name,
				});
			}
			if (info.imageblock) {
				functionInfo.imageblock = Indium::FunctionReflection::ImageblockInfo {
					info.imageblock->widthSpecializationID,
					info.imageblock->heightSpecializationID,
					info.imageblock->wordCountSpecializationID,
					info.imageblock->sampleLength,
				};
			}

			for (const auto& binding: info.bindings) {
				static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::Sample) == static_cast<uint8_t>(Indium::TextureAccessType::Sample));
				static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::Read) == static_cast<uint8_t>(Indium::TextureAccessType::Read));
				static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::Write) == static_cast<uint8_t>(Indium::TextureAccessType::Write));
				static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::ReadWrite) == static_cast<uint8_t>(Indium::TextureAccessType::ReadWrite));
				static_assert(static_cast<uint8_t>(Iridium::TextureAccessType::Fetch) == static_cast<uint8_t>(Indium::TextureAccessType::Fetch));
				Indium::BindingDescriptor descriptor;
				descriptor.type = static_cast<Indium::BindingType>(binding.type);
				descriptor.index = binding.index;
				descriptor.internalIndex = binding.internalIndex;
				descriptor.textureAccessType = static_cast<Indium::TextureAccessType>(binding.textureAccessType);
				descriptor.embeddedSamplerIndex = binding.embeddedSamplerIndex;
				descriptor.texelBuffer = binding.texelBuffer;
				descriptor.arraySize = binding.arraySize;
				descriptor.pixelSampled = binding.pixelSampled;
				descriptor.arrayLength = binding.arrayLength;
				descriptor.resourceArray = binding.arrayLength > 1;

				functionInfo.bindings.push_back(descriptor);
			}

			for (const auto& embeddedSampler: info.embeddedSamplers) {
				Indium::EmbeddedSamplerDescriptor descriptor;
				descriptor.widthAddressMode = static_cast<Indium::EmbeddedSamplerDescriptor::AddressMode>(embeddedSampler.widthAddressMode);
				descriptor.heightAddressMode = static_cast<Indium::EmbeddedSamplerDescriptor::AddressMode>(embeddedSampler.heightAddressMode);
				descriptor.depthAddressMode = static_cast<Indium::EmbeddedSamplerDescriptor::AddressMode>(embeddedSampler.depthAddressMode);
				descriptor.magnificationFilter = static_cast<Indium::EmbeddedSamplerDescriptor::Filter>(embeddedSampler.magnificationFilter);
				descriptor.minificationFilter = static_cast<Indium::EmbeddedSamplerDescriptor::Filter>(embeddedSampler.minificationFilter);
				descriptor.mipmapFilter = static_cast<Indium::EmbeddedSamplerDescriptor::MipFilter>(embeddedSampler.mipmapFilter);
				descriptor.usesNormalizedCoordinates = embeddedSampler.usesNormalizedCoordinates;
				descriptor.compareFunction = static_cast<Indium::EmbeddedSamplerDescriptor::CompareFunction>(embeddedSampler.compareFunction);
				descriptor.anisotropyLevel = embeddedSampler.anisotropyLevel;
				descriptor.borderColor = static_cast<Indium::EmbeddedSamplerDescriptor::BorderColor>(embeddedSampler.borderColor);
				descriptor.lodMin = embeddedSampler.lodMin;
				descriptor.lodMax = embeddedSampler.lodMax;

				functionInfo.embeddedSamplers.push_back(descriptor);
			}

			for (const auto& argument: info.arguments) {
				functionInfo.arguments.push_back(argumentInfoFromIridium(argument));
			}
			for (const auto& argumentBuffer: info.argumentBuffers) {
				functionInfo.argumentBuffers.push_back(argumentBufferInfoFromIridium(argumentBuffer));
			}

			functionInfo.readsStageInRegion = info.readsStageInRegion;
			functionInfo.gridSizeSpecializationIDs = info.gridSizeSpecializationIDs;
			functionInfo.numSamplesSpecializationID = info.numSamplesSpecializationID;
			functionInfo.staticThreadgroupMemoryLength = info.staticThreadgroupMemoryLength;
			if (const auto& flags = info.textureFlags) {
				functionInfo.textureFlags = Indium::FunctionReflection::TextureFlags { flags->pushConstantOffset, flags->pushConstantSize, flags->nullMaskOffset, flags->srgbWriteMaskOffset };
			}

			{
				std::unordered_set<std::string> interfaceNames;
				bool distinct = true;
				for (const auto& field: info.stageInterface) {
					distinct = distinct && interfaceNames.insert(field.name).second;
				}
				if (distinct) {
					for (const auto& field: info.stageInterface) {
						functionInfo.stageInterface.push_back(Indium::StageInterfaceField {
							field.name, field.type, field.location, field.perPrimitive });
					}
				}
			}

			for (const auto& constant: info.functionConstants) {
				Indium::FunctionConstantInfo converted;
				converted.name = constant.name;
				converted.type = static_cast<Indium::FunctionConstantType>(constant.type);
				converted.index = constant.index;
				converted.specializationID = constant.specializationID;
				converted.definedSpecializationID = constant.definedSpecializationID;
				converted.componentSpecializationIDs = constant.componentSpecializationIDs;
				converted.required = constant.required;
				functionInfo.functionConstants.push_back(std::move(converted));
			}

			for (const auto& argument: info.threadgroupArguments) {
				functionInfo.threadgroupArguments.push_back(Indium::ThreadgroupArgumentInfo { argument.index, argument.specializationID, argument.elementSize });
			}

			functionInfo.maxTotalThreadsPerThreadgroup = info.maxTotalThreadsPerThreadgroup;
			functionInfo.maxTotalThreadgroupsPerMeshGrid = info.maxTotalThreadgroupsPerMeshGrid;
			functionInfo.payloadMemoryLength = info.payloadMemoryLength;
			functionInfo.payloadMemoryAlignment = info.payloadMemoryAlignment;
			functionInfo.meshSharedMemoryLength = info.meshSharedMemoryLength;
		}

		return functionInfos;
	}

	uint32_t spirvExecutionModelForFunctionType(Indium::FunctionType type) {
		switch (type) {
			case Indium::FunctionType::Vertex: return 0;
			case Indium::FunctionType::PostTessellationVertex: return 2;
			case Indium::FunctionType::Fragment: return 4;
			case Indium::FunctionType::Kernel: return 5;
			case Indium::FunctionType::Object: return 5364;
			case Indium::FunctionType::Mesh: return 5365;
			default: return std::numeric_limits<uint32_t>::max();
		}
	}

	// The MSL type of a texture argument of the image type a binding is declared with; empty when it has none.
	std::string formatSpirvTextureTypeName(const Indium::SpirvImageType& image, const Indium::BindingDescriptor& binding) {
		if (image.sampledType.empty()) {
			return {};
		}

		const char* access = nullptr;
		switch (binding.textureAccessType) {
			case Indium::TextureAccessType::Sample: access = "sample"; break;
			case Indium::TextureAccessType::Read:
			case Indium::TextureAccessType::Fetch: access = "read"; break;
			case Indium::TextureAccessType::Write: access = "write"; break;
			case Indium::TextureAccessType::ReadWrite: access = "read_write"; break;
			default: return {};
		}

		// SPIR-V Dim: 0 1D, 1 2D, 2 3D, 3 Cube, 5 Buffer
		if ((image.multisampled && image.dim != 1) || (image.arrayed && (image.dim == 2 || image.dim == 5))) {
			return {};
		}

		std::string className;
		if (binding.texelBuffer || image.dim == 5) {
			className = "texture_buffer";
		} else {
			// mslc emits depth=2 ("unknown") on sampled color textures; only depth=1 on 2D/Cube is depth.
			bool isDepth = (image.depth == 1) && (image.dim == 1 || image.dim == 3);
			className = isDepth ? "depth" : "texture";
			switch (image.dim) {
				case 0: className += "1d"; break;
				case 1: className += "2d"; break;
				case 2: className += "3d"; break;
				case 3: className += "cube"; break;
				default: return {};
			}
			if (image.multisampled) {
				className += "_ms";
			}
			if (image.arrayed && image.dim != 2) {
				className += "_array";
			}
		}

		return className + "<" + image.sampledType + ", " + access + ">";
	}
}

std::vector<std::shared_ptr<Indium::PrivateDevice>> Indium::globalDeviceList;

void Indium::initGlobalDeviceList() {
	std::vector<VkPhysicalDevice> physicalDevices;
	uint32_t count = 0;

	// The devices that meet Indium's requirements, their types, and whether each reports both
	// shaderSignedZeroInfNanPreserveFloat32 and ...Float16 (see device-order.private.hpp's
	// orderDevices() doc comment for why this matters for default-device selection), in the
	// loader's order.
	std::vector<VkPhysicalDevice> accepted;
	std::vector<VkPhysicalDeviceType> acceptedTypes;
	std::vector<bool> acceptedStandardFloatControls;

auto result = DynamicVK::vkEnumeratePhysicalDevices(globalInstance, &count, nullptr);
		if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
			std::cerr << "vkEnumeratePhysicalDevices failed with VkResult " << result << std::endl;
			return;
		}

		physicalDevices.resize(count);
		result = DynamicVK::vkEnumeratePhysicalDevices(globalInstance, &count, physicalDevices.data());
		if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
			std::cerr << "vkEnumeratePhysicalDevices failed with VkResult " << result << std::endl;
			return;
		}

		if (count == 0) {
			std::cerr << "vkEnumeratePhysicalDevices reported no physical devices" << std::endl;
			return;
		}

	for (auto&& device: physicalDevices) {
		VkPhysicalDeviceProperties props;
		DynamicVK::vkGetPhysicalDeviceProperties(device, &props);

		if (VK_API_VERSION_VARIANT(props.apiVersion) != 0 || props.apiVersion < VK_API_VERSION_1_3) {
			std::cerr << "Skipping physical device " << props.deviceName
			          << ": reports Vulkan "
			          << VK_API_VERSION_VARIANT(props.apiVersion) << '.'
			          << VK_API_VERSION_MAJOR(props.apiVersion) << '.'
			          << VK_API_VERSION_MINOR(props.apiVersion)
			          << ", and 1.3 is required" << std::endl;
			continue;
		}

		VkPhysicalDeviceFeatures2 features {};
		VkPhysicalDeviceVulkan11Features features11 {};
		VkPhysicalDeviceVulkan12Features features12 {};
		VkPhysicalDeviceVulkan13Features features13 {};

		features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		features.pNext = &features11;

		features11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
		features11.pNext = &features12;

		features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
		features12.pNext = &features13;

		features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

		DynamicVK::vkGetPhysicalDeviceFeatures2(device, &features);

		if (!features12.timelineSemaphore) {
			std::cerr << "Skipping physical device " << props.deviceName
			          << ": no timelineSemaphore" << std::endl;
			continue;
		}

		VkPhysicalDeviceFloatControlsProperties floatControls {};
		floatControls.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES;
		VkPhysicalDeviceProperties2 properties2 {};
		properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties2.pNext = &floatControls;
		DynamicVK::vkGetPhysicalDeviceProperties2(device, &properties2);

		accepted.push_back(device);
		acceptedTypes.push_back(props.deviceType);
		acceptedStandardFloatControls.push_back(floatControls.shaderSignedZeroInfNanPreserveFloat32
			&& floatControls.shaderSignedZeroInfNanPreserveFloat16);
	}

	for (size_t index: orderDevices(acceptedTypes, acceptedStandardFloatControls)) {
		// All clients, including shared_from_this(), use this control block.
		// Release the instance after destruction even if weak device observers remain.
		auto device = std::shared_ptr<PrivateDevice>(new PrivateDevice(accepted[index]),
			[lifetime = retainVulkanInstance()](PrivateDevice* device) mutable {
				delete device;
				lifetime.reset();
			});
		globalDeviceList.push_back(std::move(device));
	}
};

void Indium::finitGlobalDeviceList() {
	// the command queues' threads release command buffers (and so devices) in the background
	waitForQueueActivity(std::chrono::seconds(2));
	// objects the devices keep for themselves hold a reference to the device, which would keep it from being destroyed
	for (const auto& device: globalDeviceList) {
		device->releaseCachedObjects();
	}
	globalDeviceList.clear();
};

Indium::Device::~Device() {};

Indium::PrivateDevice::PrivateDevice(VkPhysicalDevice physicalDevice):
	_physicalDevice(physicalDevice)
{
	DynamicVK::vkGetPhysicalDeviceProperties(_physicalDevice, &_properties);

	{
		VkPhysicalDeviceSubgroupProperties subgroup {};
		subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
		VkPhysicalDeviceDriverProperties driver {};
		driver.pNext = &subgroup;
		driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
		VkPhysicalDeviceFloatControlsProperties floatControls {};
		floatControls.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES;
		floatControls.pNext = &driver;
		VkPhysicalDeviceProperties2 properties2 {};
		properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties2.pNext = &floatControls;
		DynamicVK::vkGetPhysicalDeviceProperties2(_physicalDevice, &properties2);
		_shaderCapabilityFeatures.subgroupStages = subgroup.supportedStages;
		_shaderCapabilityFeatures.subgroupOperations = subgroup.supportedOperations;
		_shaderCapabilityFeatures.quadOperationsInAllStages = subgroup.quadOperationsInAllStages;
		// llvmpipe divides offset interpolation by the reciprocal W of the pixel's center.
		// Test: interpolants, with a different clip W at each vertex.
		_pullInterpolationUsesCenterW = driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE;
		_rendersLinearAttachmentsThroughCopies = driver.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
		_signedZeroInfNanPreserve = (floatControls.shaderSignedZeroInfNanPreserveFloat16 ? SignedZeroInfNanPreserve16 : 0)
			| (floatControls.shaderSignedZeroInfNanPreserveFloat32 ? SignedZeroInfNanPreserve32 : 0)
			| (floatControls.shaderSignedZeroInfNanPreserveFloat64 ? SignedZeroInfNanPreserve64 : 0);
	}

	std::vector<VkQueueFamilyProperties> queueFamilies;
	uint32_t count = 0;

	DynamicVK::vkGetPhysicalDeviceQueueFamilyProperties(_physicalDevice, &count, nullptr);
	queueFamilies.resize(count);
	DynamicVK::vkGetPhysicalDeviceQueueFamilyProperties(_physicalDevice, &count, queueFamilies.data());

	DynamicVK::vkGetPhysicalDeviceMemoryProperties(_physicalDevice, &_memoryProperties);

	uint32_t index = 0;
	size_t maxSupportedSameQueueFamily = 0;
	for (const auto& queueFamily: queueFamilies) {
		bool supportsGraphics = false;
		bool supportsCompute = false;
		bool supportsTransfer = false;
		bool supportsPresent = false;
		size_t supported = 0;

		if (queueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT) {
			supportsGraphics = true;
			++supported;
		}

		if (queueFamily.queueFlags & VK_QUEUE_COMPUTE_BIT) {
			supportsCompute = true;
			++supported;
		}

		if (queueFamily.queueFlags & VK_QUEUE_TRANSFER_BIT) {
			supportsTransfer = true;
			++supported;
		}

		if (supportsGraphics && !_graphicsQueueFamilyIndex) {
			_graphicsQueueFamilyIndex = index;
		}

		if (supportsCompute && !_computeQueueFamilyIndex) {
			_computeQueueFamilyIndex = index;
		}

		if (supportsTransfer && !_transferQueueFamilyIndex) {
			_transferQueueFamilyIndex = index;
		}

		// we want to use the same queue family as much as possible to conserve resources,
		// so if this queue family supports more operations than the currently saved queue families,
		// we want to use this queue family instead of those.

		if (supported > maxSupportedSameQueueFamily) {
			maxSupportedSameQueueFamily = supported;

			if (supportsGraphics) {
				_graphicsQueueFamilyIndex = index;
			}

			if (supportsCompute) {
				_computeQueueFamilyIndex = index;
			}

			if (supportsTransfer) {
				_transferQueueFamilyIndex = index;
			}
		}

		if (supported == 3) {
			// we've found the best queue family: one that supports everything.
			// we can stop looking now.
			break;
		}

		++index;
	}

	// TODO: we should try to ensure that the same queue is used for graphics and compute
	//       to make it to create CommandBuffers that can do either one.

	if (_graphicsQueueFamilyIndex) {
		_timestampValidBits = queueFamilies[*_graphicsQueueFamilyIndex].timestampValidBits;
		_queueFamilyIndices.insert(*_graphicsQueueFamilyIndex);
	}

	if (_computeQueueFamilyIndex) {
		_queueFamilyIndices.insert(*_computeQueueFamilyIndex);
	}

	if (_transferQueueFamilyIndex) {
		_queueFamilyIndices.insert(*_transferQueueFamilyIndex);
	}

	std::vector<VkExtensionProperties> extProps;
	DynamicVK::vkEnumerateDeviceExtensionProperties(_physicalDevice, nullptr, &count, nullptr);
	extProps.resize(count);
	DynamicVK::vkEnumerateDeviceExtensionProperties(_physicalDevice, nullptr, &count, extProps.data());

	// createLogicalDevice() enables every feature the device has; remember the ones that a per-draw state or
	// visibility results need, and what arrays of descriptors need
	auto descriptorIndexing = static_cast<Feature>(0);
	{
		VkPhysicalDeviceVulkan11Features supported11 {};
		supported11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
		VkPhysicalDeviceVulkan12Features supported12 {};
		supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
		supported11.pNext = &supported12;
		VkPhysicalDeviceVulkan13Features supported13 {};
		supported13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
		supported12.pNext = &supported13;
		VkPhysicalDeviceFeatures2 supported {};
		supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		supported.pNext = &supported11;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &supported);
		_fillModeNonSolid = supported.features.fillModeNonSolid;
		_depthClamp = supported.features.depthClamp;
		_sampleRateShading = supported.features.sampleRateShading;
		_multiViewport = supported.features.multiViewport;
		_shaderClipDistance = supported.features.shaderClipDistance;
		_geometryShader = supported.features.geometryShader;
		_tessellationShader = supported.features.tessellationShader;
		_shaderDrawParameters = supported11.shaderDrawParameters;
		_shaderOutputLayer = supported12.shaderOutputLayer;
		_shaderOutputViewportIndex = supported12.shaderOutputViewportIndex;
		_depthBounds = supported.features.depthBounds;
		_occlusionQueryPrecise = supported.features.occlusionQueryPrecise;
		_hostQueryReset = supported12.hostQueryReset;
		_shaderCapabilityFeatures.storageBuffer8BitAccess = supported12.storageBuffer8BitAccess;
		_shaderCapabilityFeatures.uniformAndStorageBuffer8BitAccess = supported12.uniformAndStorageBuffer8BitAccess;
		_shaderCapabilityFeatures.storagePushConstant8 = supported12.storagePushConstant8;
		_shaderCapabilityFeatures.shaderBufferInt64Atomics = supported12.shaderBufferInt64Atomics;
		_shaderCapabilityFeatures.shaderSharedInt64Atomics = supported12.shaderSharedInt64Atomics;
		_shaderCapabilityFeatures.shaderInt8 = supported12.shaderInt8;
		_shaderCapabilityFeatures.shaderInt16 = supported.features.shaderInt16;
		_shaderCapabilityFeatures.shaderInt64 = supported.features.shaderInt64;
		_shaderCapabilityFeatures.shaderFloat64 = supported.features.shaderFloat64;
		_shaderCapabilityFeatures.shaderFloat16 = supported12.shaderFloat16;
		_shaderCapabilityFeatures.shaderSubgroupExtendedTypes = supported12.shaderSubgroupExtendedTypes;
		_shaderCapabilityFeatures.shaderDemoteToHelperInvocation = supported13.shaderDemoteToHelperInvocation;
		_shaderCapabilityFeatures.sampleRateShading = supported.features.sampleRateShading;
		_shaderCapabilityFeatures.imageCubeArray = supported.features.imageCubeArray;
		_shaderCapabilityFeatures.fragmentStoresAndAtomics = supported.features.fragmentStoresAndAtomics;
		_shaderCapabilityFeatures.vulkanMemoryModel = supported12.vulkanMemoryModel;
		_shaderCapabilityFeatures.vulkanMemoryModelDeviceScope = supported12.vulkanMemoryModelDeviceScope;

		auto add = [&](bool supportedFeature, Feature feature) {
			if (supportedFeature) {
				descriptorIndexing = descriptorIndexing | feature;
			}
		};
		add(supported12.descriptorBindingPartiallyBound, Feature::PartiallyBoundDescriptors);
		add(supported.features.shaderSampledImageArrayDynamicIndexing, Feature::DynamicSampledImageArrays);
		add(supported.features.shaderStorageImageArrayDynamicIndexing, Feature::DynamicStorageImageArrays);
		add(supported12.shaderSampledImageArrayNonUniformIndexing, Feature::NonUniformSampledImageArrays);
		add(supported12.shaderStorageImageArrayNonUniformIndexing, Feature::NonUniformStorageImageArrays);
		add(supported12.shaderUniformTexelBufferArrayDynamicIndexing, Feature::DynamicUniformTexelBufferArrays);
		add(supported12.shaderStorageTexelBufferArrayDynamicIndexing, Feature::DynamicStorageTexelBufferArrays);
		add(supported12.shaderUniformTexelBufferArrayNonUniformIndexing, Feature::NonUniformUniformTexelBufferArrays);
		add(supported12.shaderStorageTexelBufferArrayNonUniformIndexing, Feature::NonUniformStorageTexelBufferArrays);
	}

	// put required extensions in _enabledExtensions here
	auto indiumFeatures = descriptorIndexing;

	std::vector<std::pair<const char*, Feature>> optionalExtensions {
		// put optional extensions here
		{ VK_KHR_SWAPCHAIN_EXTENSION_NAME, Feature::Swapchain },
		{ VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, Feature::ExternalMemoryFD },
		{ VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, Feature::ExternalSemaphoreFD },
		{ VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME, Feature::NonSemanticInfo },
		{ VK_EXT_MEMORY_BUDGET_EXTENSION_NAME, Feature::MemoryBudget },
		{ VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, Feature::ExternalMemoryDMABuf },
		{ VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME, Feature::ImageDRMFormatModifier },
		{ VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, Feature::ExternalMemoryHost },
		// No feature struct: the extension only adds vkSetHdrMetadataEXT.
		{ VK_EXT_HDR_METADATA_EXTENSION_NAME, Feature::HdrMetadata },
		// No feature struct: a fragment function that writes the stencil reference ([[stencil]]) is SPIR-V with the
		// StencilExportEXT capability, which a module may declare only with this extension enabled.
		{ VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME, Feature::ShaderStencilExport },
		{ VK_EXT_POST_DEPTH_COVERAGE_EXTENSION_NAME, Feature::PostDepthCoverage },
	};

	for (const auto& prop: extProps) {
		for (const auto& [name, feature]: optionalExtensions) {
			if (strcmp(prop.extensionName, name) == 0) {
				_enabledExtensions.push_back(name);
				indiumFeatures = indiumFeatures | feature;
			}
		}
	}

	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric {};
		barycentric.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &barycentric;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (barycentric.fragmentShaderBarycentric) {
			_enabledExtensions.push_back(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
			indiumFeatures = indiumFeatures | Feature::FragmentShaderBarycentric;
		}
	}

	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock {};
		interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &interlock;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (interlock.fragmentShaderPixelInterlock || interlock.fragmentShaderSampleInterlock) {
			_enabledExtensions.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
			if (interlock.fragmentShaderPixelInterlock) {
				indiumFeatures = indiumFeatures | Feature::FragmentShaderPixelInterlock;
			}
			if (interlock.fragmentShaderSampleInterlock) {
				indiumFeatures = indiumFeatures | Feature::FragmentShaderSampleInterlock;
			}
		}
	}

	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures {};
		meshFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &meshFeatures;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (meshFeatures.taskShader && meshFeatures.meshShader) {
			_enabledExtensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
			indiumFeatures = indiumFeatures | Feature::MeshShader;
			_meshShader = true;
			_shaderCapabilityFeatures.meshShader = true;
			_meshShaderProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT;
			VkPhysicalDeviceProperties2 properties {};
			properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			properties.pNext = &_meshShaderProperties;
			DynamicVK::vkGetPhysicalDeviceProperties2(_physicalDevice, &properties);
		}
	}

	// Enable only nullDescriptor from VK_EXT_robustness2, not its costlier robust access features: it
	// lets an unbound vertex buffer or texture be bound as VK_NULL_HANDLE, which reads as zero.
	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceRobustness2FeaturesEXT robustness2 {};
		robustness2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &robustness2;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (robustness2.nullDescriptor) {
			_enabledExtensions.push_back(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
			_nullDescriptor = true;
		}
	}

	// The extension adds formats to the device and its feature has to be enabled to use them.
	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_KHR_MAINTENANCE_5_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5 {};
		maintenance5.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &maintenance5;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (maintenance5.maintenance5) {
			_enabledExtensions.push_back(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
			indiumFeatures = indiumFeatures | Feature::Maintenance5;
		}
	}

	// Calibration needs both the device clock and the monotonic host clock.
	if (DynamicVK::vkGetPhysicalDeviceCalibrateableTimeDomainsEXT.isAvailable() &&
	    std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0;
	})) {
		uint32_t count = 0;
		if (DynamicVK::vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(_physicalDevice, &count, nullptr) == VK_SUCCESS) {
			std::vector<VkTimeDomainEXT> domains(count);
			if (DynamicVK::vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(_physicalDevice, &count, domains.data()) == VK_SUCCESS &&
			    std::find(domains.begin(), domains.end(), VK_TIME_DOMAIN_DEVICE_EXT) != domains.end() &&
			    std::find(domains.begin(), domains.end(), VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT) != domains.end()) {
				_enabledExtensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
				_calibratedTimestamps = true;
			}
		}
	}

	// 32-bit float atomics (atomic_float in Metal): load, store, exchange and add on buffers and shared memory. The
	// features are enabled when the device is created (see createLogicalDevice()).
	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomicFloat {};
		atomicFloat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &atomicFloat;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (atomicFloat.shaderBufferFloat32Atomics || atomicFloat.shaderBufferFloat32AtomicAdd || atomicFloat.shaderSharedFloat32Atomics || atomicFloat.shaderSharedFloat32AtomicAdd) {
			_enabledExtensions.push_back(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);
			indiumFeatures = indiumFeatures | Feature::ShaderAtomicFloat;
		}
	}

	if (std::any_of(extProps.begin(), extProps.end(), [](const VkExtensionProperties& prop) {
		return strcmp(prop.extensionName, VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME) == 0;
	})) {
		VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT imageAtomic64 {};
		imageAtomic64.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &imageAtomic64;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		if (imageAtomic64.shaderImageInt64Atomics) {
			_enabledExtensions.push_back(VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME);
			_shaderCapabilityFeatures.shaderImageInt64Atomics = true;
		}
	}

	// Knowing when a presented image reached the display: VK_KHR_present_id numbers presents and
	// VK_KHR_present_wait waits for one. Both features are enabled when the device is created.
	{
		auto hasExtension = [&](const char* name) {
			return std::any_of(extProps.begin(), extProps.end(), [&](const VkExtensionProperties& prop) {
				return strcmp(prop.extensionName, name) == 0;
			});
		};

		if (hasExtension(VK_KHR_PRESENT_ID_EXTENSION_NAME) && hasExtension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME) && !!(indiumFeatures & Feature::Swapchain)) {
			VkPhysicalDevicePresentIdFeaturesKHR presentId {};
			presentId.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
			VkPhysicalDevicePresentWaitFeaturesKHR presentWait {};
			presentWait.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
			presentWait.pNext = &presentId;
			VkPhysicalDeviceFeatures2 query {};
			query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
			query.pNext = &presentWait;
			DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
			if (presentId.presentId && presentWait.presentWait) {
				_enabledExtensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
				_enabledExtensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
				indiumFeatures = indiumFeatures | Feature::PresentWait;
			}
		}
	}

	_features = indiumFeatures;

	// VK_FORMAT_A8_UNORM_KHR comes with VK_KHR_maintenance5 (core in Vulkan 1.4). It is only useful for A8Unorm
	// if everything Metal allows a texture to do can be done with it.
	if (!!(_features & Feature::Maintenance5)) {
		VkFormatProperties formatProperties {};
		DynamicVK::vkGetPhysicalDeviceFormatProperties(_physicalDevice, VK_FORMAT_A8_UNORM_KHR, &formatProperties);
		constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
			| VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
			| VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
		_nativeA8Unorm = (formatProperties.optimalTilingFeatures & required) == required;
	}

	// The extended-range formats are R32G32B32A32_SFLOAT images (see extended-range.private.hpp), which a texture
	// of any usage may be, so everything Metal lets such a texture do has to work with the format.
	{
		VkFormatProperties formatProperties {};
		DynamicVK::vkGetPhysicalDeviceFormatProperties(_physicalDevice, VK_FORMAT_R32G32B32A32_SFLOAT, &formatProperties);
		constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
			| VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
			| VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
		_extendedRange = (formatProperties.optimalTilingFeatures & required) == required;
	}
};

void Indium::PrivateDevice::createLogicalDevice() {
	std::unique_lock creationLock(_logicalDeviceMutex);

	if (_logicalDeviceCreated.load(std::memory_order_relaxed)) {
		return;
	}

	std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
	std::vector<float> queuePriorities = { 1.0f };

	for (const auto& index: _queueFamilyIndices) {
		VkDeviceQueueCreateInfo createInfo {};
		createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		createInfo.queueFamilyIndex = index;
		createInfo.pQueuePriorities = queuePriorities.data();
		createInfo.queueCount = queuePriorities.size();
		queueCreateInfos.push_back(createInfo);
	}

	VkPhysicalDeviceFeatures2 features {};
	VkPhysicalDeviceVulkan11Features features11 {};
	VkPhysicalDeviceVulkan12Features features12 {};
	VkPhysicalDeviceVulkan13Features features13 {};

	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features.pNext = &features11;

	features11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
	features11.pNext = &features12;

	features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	features12.pNext = &features13;

	features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

	DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &features);

	VkPhysicalDeviceRobustness2FeaturesEXT robustness2 {};
	if (_nullDescriptor) {
		robustness2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
		robustness2.nullDescriptor = VK_TRUE;
		features13.pNext = &robustness2;
	}

	VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5 {};
	if (!!(_features & Feature::Maintenance5)) {
		maintenance5.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
		maintenance5.maintenance5 = VK_TRUE;
		maintenance5.pNext = features13.pNext;
		features13.pNext = &maintenance5;
	}

	// enable the float atomics the device has, and nothing else the extension offers
	VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomicFloat {};
	if (!!(_features & Feature::ShaderAtomicFloat)) {
		atomicFloat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
		VkPhysicalDeviceFeatures2 query {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query.pNext = &atomicFloat;
		DynamicVK::vkGetPhysicalDeviceFeatures2(_physicalDevice, &query);
		VkPhysicalDeviceShaderAtomicFloatFeaturesEXT enabled {};
		enabled.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
		enabled.shaderBufferFloat32Atomics = atomicFloat.shaderBufferFloat32Atomics;
		enabled.shaderBufferFloat32AtomicAdd = atomicFloat.shaderBufferFloat32AtomicAdd;
		enabled.shaderSharedFloat32Atomics = atomicFloat.shaderSharedFloat32Atomics;
		enabled.shaderSharedFloat32AtomicAdd = atomicFloat.shaderSharedFloat32AtomicAdd;
		atomicFloat = enabled;
		atomicFloat.pNext = features13.pNext;
		features13.pNext = &atomicFloat;
	}

	VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT imageAtomic64 {};
	if (_shaderCapabilityFeatures.shaderImageInt64Atomics) {
		imageAtomic64.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT;
		imageAtomic64.shaderImageInt64Atomics = VK_TRUE;
		imageAtomic64.pNext = features13.pNext;
		features13.pNext = &imageAtomic64;
	}

	VkPhysicalDevicePresentIdFeaturesKHR presentId {};
	VkPhysicalDevicePresentWaitFeaturesKHR presentWait {};
	if (!!(_features & Feature::PresentWait)) {
		presentId.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
		presentId.presentId = VK_TRUE;
		presentWait.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
		presentWait.presentWait = VK_TRUE;
		presentWait.pNext = &presentId;
		presentId.pNext = features13.pNext;
		features13.pNext = &presentWait;
	}

	VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric {};
	if (!!(_features & Feature::FragmentShaderBarycentric)) {
		barycentric.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR;
		barycentric.fragmentShaderBarycentric = VK_TRUE;
		barycentric.pNext = features13.pNext;
		features13.pNext = &barycentric;
	}

	VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock {};
	if (!!(_features & Feature::FragmentShaderPixelInterlock)
		|| !!(_features & Feature::FragmentShaderSampleInterlock)) {
		interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
		interlock.fragmentShaderPixelInterlock = !!(_features & Feature::FragmentShaderPixelInterlock);
		interlock.fragmentShaderSampleInterlock = !!(_features & Feature::FragmentShaderSampleInterlock);
		interlock.pNext = features13.pNext;
		features13.pNext = &interlock;
	}

	VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures {};
	if (!!(_features & Feature::MeshShader)) {
		meshFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
		meshFeatures.taskShader = VK_TRUE;
		meshFeatures.meshShader = VK_TRUE;
		meshFeatures.pNext = features13.pNext;
		features13.pNext = &meshFeatures;
	}

	VkDeviceCreateInfo deviceCreateInfo {};
	deviceCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	deviceCreateInfo.pQueueCreateInfos = queueCreateInfos.data();
	deviceCreateInfo.queueCreateInfoCount = queueCreateInfos.size();
	deviceCreateInfo.pNext = &features; // enable all features
	deviceCreateInfo.enabledExtensionCount = _enabledExtensions.size();
	deviceCreateInfo.ppEnabledExtensionNames = _enabledExtensions.data();
	if (DynamicVK::vkCreateDevice(_physicalDevice, &deviceCreateInfo, nullptr, &_device) != VK_SUCCESS) {
		// TODO
		abort();
	}

	for (const auto& index: _queueFamilyIndices) {
		VkQueue queue;
		DynamicVK::vkGetDeviceQueue(_device, index, 0, &queue);

		if (_graphicsQueueFamilyIndex && *_graphicsQueueFamilyIndex == index) {
			_graphicsQueue = queue;
		}

		if (_computeQueueFamilyIndex && *_computeQueueFamilyIndex == index) {
			_computeQueue = queue;
		}

		if (_transferQueueFamilyIndex && *_transferQueueFamilyIndex == index) {
			_transferQueue = queue;
		}
	}

	// create the event loop semaphore

	VkSemaphoreTypeCreateInfo semaphoreTypeInfo {};
	semaphoreTypeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	semaphoreTypeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	// a wakeup that came before the device, while no poll was waiting for it, is counted, so the next poll ends
	// (wakeupEventLoop() sets the flag under _logicalDeviceMutex, which is held here, and no wakeup is signalled before
	// the device exists)
	if (_wakeupBeforeCreation) {
		_wakeupBeforeCreation = false;
		_wakeupsSignaled = 1;
		semaphoreTypeInfo.initialValue = 1;
	}

	VkSemaphoreCreateInfo semaphoreCreateInfo {};
	semaphoreCreateInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	semaphoreCreateInfo.pNext = &semaphoreTypeInfo;

	VkSemaphore wakeupSemaphore;
	if (DynamicVK::vkCreateSemaphore(_device, &semaphoreCreateInfo, nullptr, &wakeupSemaphore) != VK_SUCCESS) {
		// TODO
		abort();
	}

	{
		std::unique_lock lock(_eventLoopMutex);
		_eventLoopSemaphores.push_back(wakeupSemaphore);
		// unused: a poll waits for the wakeup after the ones it has seen (_wakeupsSeen)
		_eventLoopWaitValues.push_back(0);
		_eventLoopCallbacks.push_back(nullptr);
	}

	if (_graphicsQueueFamilyIndex || _computeQueueFamilyIndex) {
		VkCommandPoolCreateInfo createInfo {};
		createInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		createInfo.queueFamilyIndex = _graphicsQueueFamilyIndex ? *_graphicsQueueFamilyIndex : *_computeQueueFamilyIndex;

		if (DynamicVK::vkCreateCommandPool(_device, &createInfo, nullptr, &_oneshotCommandPool) != VK_SUCCESS) {
			// TODO
			abort();
		}
	}

	{
		PipelineCacheIdentity identity;
		identity.vendorID = _properties.vendorID;
		identity.deviceID = _properties.deviceID;
		identity.driverVersion = _properties.driverVersion;
		std::copy(std::begin(_properties.pipelineCacheUUID), std::end(_properties.pipelineCacheUUID), identity.pipelineCacheUUID.begin());
		identity.deviceUUID = deviceUUID();
		_pipelineCache = std::make_unique<PipelineCache>(_device, identity, PipelineCache::defaultDirectory(), PipelineCache::fileNameFor(identity, PipelineCache::currentExecutablePath()));
	}

	_logicalDeviceCreated.store(true, std::memory_order_release);

	// a poller that started before the device existed is waiting for it
	_logicalDeviceCondition.notify_all();
};

Indium::TimestampConvertKernel& Indium::PrivateDevice::timestampConvertKernel() {
	std::call_once(_timestampConvertKernelOnce, [this]() {
		_timestampConvertKernel = std::make_unique<TimestampConvertKernel>(*this);
	});
	return *_timestampConvertKernel;
};

Indium::PrivateDevice::~PrivateDevice() {
	if (!_logicalDeviceCreated.load(std::memory_order_acquire)) {
		// nothing was created: render passes and memory blocks only exist once the device does
		return;
	}
	_textureUploader.releaseAll();
	_resourceHeap.reset();
	_extendedRangeKernel.reset();
	_timestampConvertKernel.reset();
	_commandTimestampPool.reset();
	// every buffer and texture holds a reference to the device, so none is left
	_memoryPool.releaseAll(_device);
	// saves the cache; every pipeline made with it is gone with the pipeline states, which hold the device
	_pipelineCache.reset();
	for (const auto& [key, renderPass]: _renderPasses) {
		DynamicVK::vkDestroyRenderPass(_device, renderPass, nullptr);
	}
	if (_oneshotCommandPool) {
		DynamicVK::vkDestroyCommandPool(_device, _oneshotCommandPool, nullptr);
	}
	if (_lossCheckFence != VK_NULL_HANDLE) {
		if (_lossCheckPending) {
			DynamicVK::vkWaitForFences(_device, 1, &_lossCheckFence, VK_TRUE, UINT64_MAX);
		}
		DynamicVK::vkDestroyFence(_device, _lossCheckFence, nullptr);
	}
	DynamicVK::vkDestroySemaphore(_device, _eventLoopSemaphores[0], nullptr);
	DynamicVK::vkDestroyDevice(_device, nullptr);
};

Indium::CommandTimestampPool* Indium::PrivateDevice::commandTimestampPool()
{
	ensureLogicalDevice();
	std::lock_guard<std::mutex> lock(_commandTimestampPoolMutex);
	if (!_commandTimestampPool && _timestampValidBits != 0) {
		_commandTimestampPool = std::make_unique<CommandTimestampPool>(*this);
	}
	return _commandTimestampPool.get();
}

Indium::ResourceHeap& Indium::PrivateDevice::resourceHeap() {
	std::call_once(_resourceHeapOnce, [&]() {
		_resourceHeap = std::make_unique<ResourceHeap>(*this);
	});
	return *_resourceHeap;
};

std::string Indium::PrivateDevice::name() const {
	return _properties.deviceName;
};

/*
	Metal's `recommendedMaxWorkingSetSize` is "an approximation of how much memory
	this device can use with good performance", beyond which "the device is likely
	to be overcommitted and incur a performance penalty". It is a soft byte
	budget on the total of all resources, so the honest Vulkan analogue is a memory
	budget, not a limit: `heapBudget` is defined as how much the process can
	allocate from a heap before allocations fail or degrade, which is the same
	quantity.

	`maxMemoryAllocationCount` is deliberately not used. It counts VkDeviceMemory
	objects, not bytes, so it cannot bound a working set: an app holding one 8 GB
	buffer is one allocation and a single 1 MB buffer is also one, and the two
	differ by three orders of magnitude in the only unit Metal's property is
	measured in.

	A heap budget is only reported for heaps the device actually lets the app use,
	and it excludes what other processes already hold, which is precisely the
	overcommitment Metal warns about. Without the extension there is no budget, so
	the heap size is reported instead: the physical capacity of the device's own
	memory, which is an upper bound on what can be used and the only figure the
	device states about itself. It overstates availability where another process
	is already resident, which is why a driver that can do better should say so.

	Device-local heaps are the ones Metal resources are backed by; a non-local heap
	is host RAM reachable over a slower path, and counting it would report a
	working set the device cannot actually sustain at that speed. A device with no
	device-local heap at all still has memory, so every heap counts in that case.
*/
/*
	A buffer is one VkBuffer backed by one VkDeviceMemory, so a request can only
	succeed if it passes all three limits: the largest VkBuffer
	(`maxBufferSize`, Vulkan 1.3), the largest single allocation
	(`maxMemoryAllocationSize`, Vulkan 1.1), and the physical size of the heap the
	allocation would come from. Drivers may advertise the first two far above what
	the device holds (an 8 GB heap behind a 128 GB limit), so the largest
	device-local heap bounds the result too. Without a device-local heap, every
	heap counts, as in recommendedMaxWorkingSetSize().
*/
bool Indium::PrivateDevice::supportsDepth24Stencil8PixelFormat() const {
	VkFormatProperties properties {};
	DynamicVK::vkGetPhysicalDeviceFormatProperties(_physicalDevice, VK_FORMAT_D24_UNORM_S8_UINT, &properties);
	return (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
};

bool Indium::PrivateDevice::supportsShaderBarycentricCoordinates() const {
	return !!(_features & Feature::FragmentShaderBarycentric);
}

bool Indium::PrivateDevice::supportsRasterOrderGroups() const {
	return !!(_features & Feature::FragmentShaderPixelInterlock) && _shaderCapabilityFeatures.vulkanMemoryModel
		&& _shaderCapabilityFeatures.fragmentStoresAndAtomics;
}

bool Indium::PrivateDevice::supportsPixelFormatSampling(PixelFormat format, bool filtered) const {
	VkFormat vkFormat = VK_FORMAT_UNDEFINED;
	try {
		vkFormat = textureVkFormat(format);
	} catch (const BadEnumValue&) {
		return false;
	}
	if (vkFormat == VK_FORMAT_UNDEFINED) {
		return false;
	}
	VkFormatProperties properties {};
	DynamicVK::vkGetPhysicalDeviceFormatProperties(_physicalDevice, vkFormat, &properties);
	VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if (filtered) {
		required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	}
	return (properties.optimalTilingFeatures & required) == required;
};

bool Indium::Device::supportsPixelFormatReadWrite(PixelFormat format) const {
	auto device = dynamic_cast<const PrivateDevice*>(this);
	return device && device->supportsPixelFormatReadWrite(format);
};

bool Indium::PrivateDevice::supportsPixelFormatReadWrite(PixelFormat format) const {
	VkFormat vkFormat = VK_FORMAT_UNDEFINED;
	try {
		vkFormat = textureVkFormat(format);
	} catch (const BadEnumValue&) {
		return false;
	}
	if (vkFormat == VK_FORMAT_UNDEFINED) {
		return false;
	}
	VkFormatProperties3 properties3 {};
	properties3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
	VkFormatProperties2 properties {};
	properties.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
	properties.pNext = &properties3;
	DynamicVK::vkGetPhysicalDeviceFormatProperties2(_physicalDevice, vkFormat, &properties);

	// Both Metal shader frontends use storage images with SPIR-V image format Unknown.
	constexpr VkFormatFeatureFlags2 required = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |
		VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
	return (properties3.optimalTilingFeatures & required) == required;
};

bool Indium::PrivateDevice::supportsPixelFormatMSAA(PixelFormat format, uint32_t sampleCount) const {
	if (sampleCount == 0 || (sampleCount & (sampleCount - 1)) != 0) {
		return false;
	}
	if (pixelFormatIsStencilView(format)) {
		format = stencilViewParentFormat(format);
	}
	VkImageAspectFlags aspect = pixelFormatToVkImageAspectFlags(format);
	if (aspect == VK_IMAGE_ASPECT_NONE_KHR) {
		return false;
	}
	if (aspect == VK_IMAGE_ASPECT_COLOR_BIT && pixelFormatIsCompressed(format)) {
		return false;
	}
	VkFormat vkFormat = VK_FORMAT_UNDEFINED;
	try {
		vkFormat = textureVkFormat(format);
	} catch (const BadEnumValue&) {
		return false;
	}
	if (vkFormat == VK_FORMAT_UNDEFINED) {
		return false;
	}
	VkImageUsageFlags usage = (aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
		? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
		: VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	VkImageFormatProperties properties {};
	VkResult res = DynamicVK::vkGetPhysicalDeviceImageFormatProperties(
		_physicalDevice,
		vkFormat,
		VK_IMAGE_TYPE_2D,
		VK_IMAGE_TILING_OPTIMAL,
		usage,
		0,
		&properties
	);
	if (res != VK_SUCCESS) {
		return false;
	}
	return (properties.sampleCounts & sampleCount) != 0;
};

Indium::PixelFormatCapability Indium::PrivateDevice::pixelFormatCapabilities(PixelFormat format) const {
	// a stencil view has no Vulkan format of its own: it is the stencil aspect of its combined texture
	bool stencilView = pixelFormatIsStencilView(format);
	PixelFormat textureFormat = stencilView ? stencilViewParentFormat(format) : format;
	VkFormat vkFormat = VK_FORMAT_UNDEFINED;
	try {
		vkFormat = textureVkFormat(textureFormat);
	} catch (const BadEnumValue&) {
		return PixelFormatCapability::None;
	}
	VkImageAspectFlags aspect = stencilView ? VK_IMAGE_ASPECT_STENCIL_BIT : pixelFormatToVkImageAspectFlags(textureFormat);
	if (vkFormat == VK_FORMAT_UNDEFINED || aspect == VK_IMAGE_ASPECT_NONE_KHR) {
		return PixelFormatCapability::None;
	}

	VkFormatProperties3 formatFeatures { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
	VkFormatProperties2 properties { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &formatFeatures };
	DynamicVK::vkGetPhysicalDeviceFormatProperties2(_physicalDevice, vkFormat, &properties);
	const auto features = formatFeatures.optimalTilingFeatures;
	if ((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0) {
		return PixelFormatCapability::None;
	}

	PixelFormatCapability capabilities = PixelFormatCapability::Sample;
	// filtering applies to color and depth values; stencil values are never filtered
	if ((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0 && (aspect & (VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT)) != 0) {
		capabilities |= PixelFormatCapability::Filter;
	}
	if (aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
		if ((features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0) {
			capabilities |= PixelFormatCapability::Write;
			constexpr auto formatless = VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT
				| VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
			if ((features & formatless) == formatless) {
				capabilities |= PixelFormatCapability::ReadWrite;
			}
		}
		if ((features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0) {
			capabilities |= PixelFormatCapability::Color;
		}
		if ((features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0) {
			capabilities |= PixelFormatCapability::Blend;
		}
	} else if ((features & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0) {
		if ((aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0) {
			capabilities |= PixelFormatCapability::Depth;
		}
		if ((aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0) {
			capabilities |= PixelFormatCapability::Stencil;
		}
	}

	// every Metal device that multisamples a format supports 4 samples of it
	if (!!(capabilities & (PixelFormatCapability::Color | PixelFormatCapability::Depth | PixelFormatCapability::Stencil)) && supportsPixelFormatMSAA(format, 4)) {
		capabilities |= PixelFormatCapability::MSAA;
		// a resolve averages the samples, which Vulkan defines for exactly the color formats that can be
		// blended (never the integer ones); depth and stencil resolves are not implemented
		if (!!(capabilities & PixelFormatCapability::Blend)) {
			capabilities |= PixelFormatCapability::Resolve;
		}
	}
	return capabilities;
};

uint32_t Indium::PrivateDevice::maxPerStageDescriptorSamplers() const {
	return _properties.limits.maxPerStageDescriptorSamplers;
};

bool Indium::PrivateDevice::supportsTessellation() const {
	return tessellationShaderEnabled();
}

Indium::Size Indium::PrivateDevice::sparseTileSize(TextureType textureType, PixelFormat pixelFormat, uint32_t sampleCount, size_t tileSizeInBytes) const {
	if (sampleCount == 0 || (sampleCount & (sampleCount - 1)) != 0 || tileSizeInBytes == 0 || pixelFormat == PixelFormat::Invalid) {
		return { 0, 0, 0 };
	}
	if (textureType == TextureType::eTextureBuffer) {
		return { 0, 0, 0 };
	}
	// Metal's tile is the blocks of one plane that fit the page, whatever the device: a function of the block size and
	// the page alone (see sparseTileSizeFromBytes). The granularity Vulkan reports for a sparse image is not used: it
	// is the device's own and differs from Metal's (a combined depth-stencil image reports one granularity for both
	// planes, and a compressed format's is not in the units this answer is in).
	return sparseTileSizeFromBytes(textureType, sparseTileBlock(pixelFormat), sampleCount, tileSizeInBytes);
};

size_t Indium::PrivateDevice::minimumLinearTextureAlignment(PixelFormat format) const {
	VkFormat vkFormat = VK_FORMAT_UNDEFINED;
	try {
		vkFormat = textureVkFormat(format);
	} catch (const BadEnumValue&) {
		return 0;
	}
	size_t bytesPerPixel = pixelFormatToByteCount(format);
	if (vkFormat == VK_FORMAT_UNDEFINED || bytesPerPixel == 0) {
		return 0;
	}

	if (pixelFormatToVkImageAspectFlags(format) != VK_IMAGE_ASPECT_COLOR_BIT || pixelFormatIsCompressed(format)) {
		return 0;
	}

	// the image of an extended-range texture is not laid out like its bytes, so no buffer can hold one
	if (pixelFormatIsExtendedRange(format)) {
		return 0;
	}

	// A buffer's rows may be at any multiple of 16 bytes: a texture whose image can lie there is a linear image,
	// and any other is an image of its own that is copied to and from the buffer (see Buffer::newTexture()).
	return std::max<size_t>(16, bytesPerPixel);
};

bool Indium::PrivateDevice::supportsTextureSampleCount(uint32_t sampleCount) const {
	// a VkSampleCountFlagBits value is its sample count, a power of two
	if (sampleCount == 0 || (sampleCount & (sampleCount - 1)) != 0) {
		return false;
	}
	const auto& limits = _properties.limits;
	return (limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & sampleCount) != 0;
};

uint32_t Indium::PrivateDevice::vendorID() const {
	return _properties.vendorID;
};

uint32_t Indium::PrivateDevice::deviceID() const {
	return _properties.deviceID;
};

Indium::DeviceType Indium::PrivateDevice::deviceType() const {
	switch (_properties.deviceType) {
		case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return DeviceType::IntegratedGPU;
		case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return DeviceType::DiscreteGPU;
		case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return DeviceType::VirtualGPU;
		case VK_PHYSICAL_DEVICE_TYPE_CPU:            return DeviceType::CPU;
		default:                                     return DeviceType::Other;
	}
};

uint64_t Indium::PrivateDevice::currentAllocatedSize() const {
	return _memoryPool.counters().liveBytes;
};

Indium::DeviceStatistics Indium::PrivateDevice::statistics() const {
	auto counters = _memoryPool.counters();
	DeviceStatistics result {};
	result.allocatedBytes = counters.liveBytes;
	result.peakAllocatedBytes = counters.peakBytes;
	result.liveAllocations = counters.liveAllocations;
	result.totalAllocations = counters.totalAllocations;
	result.totalAllocatedBytes = counters.totalBytes;
	result.liveMemoryObjects = counters.liveMemoryObjects;
	result.totalMemoryObjects = counters.totalMemoryObjects;
	result.liveHeaps = _liveHeaps.load();
	result.liveHeapBytes = _liveHeapBytes.load();
	result.totalHeaps = _totalHeaps.load();
	return result;
};

bool Indium::PrivateDevice::supportsPipelineTiming() const {
	return _hostQueryReset && _timestampValidBits != 0 && _properties.limits.timestampComputeAndGraphics;
};

void Indium::PrivateDevice::setPipelineTimingEnabled(bool enabled) {
	_pipelineTiming.store(enabled && supportsPipelineTiming(), std::memory_order_relaxed);
};

void Indium::PrivateDevice::noteHeapCreated(uint64_t size) {
	++_liveHeaps;
	++_totalHeaps;
	_liveHeapBytes += size;
};

void Indium::PrivateDevice::noteHeapDestroyed(uint64_t size) {
	--_liveHeaps;
	_liveHeapBytes -= size;
};

std::vector<Indium::MemoryHeap> Indium::PrivateDevice::memoryHeaps() const {
	std::vector<MemoryHeap> heaps;
	for (uint32_t i = 0; i < _memoryProperties.memoryHeapCount; ++i) {
		const auto& heap = _memoryProperties.memoryHeaps[i];
		heaps.push_back(MemoryHeap { heap.size, (heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 });
	}
	return heaps;
};

std::array<uint8_t, 16> Indium::PrivateDevice::deviceUUID() const {
	VkPhysicalDeviceIDProperties idProperties {};
	idProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	VkPhysicalDeviceProperties2 properties {};
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &idProperties;
	DynamicVK::vkGetPhysicalDeviceProperties2(_physicalDevice, &properties);

	std::array<uint8_t, 16> uuid {};
	static_assert(sizeof(idProperties.deviceUUID) == 16);
	std::copy(std::begin(idProperties.deviceUUID), std::end(idProperties.deviceUUID), uuid.begin());
	return uuid;
};

std::optional<uint32_t> Indium::PrivateDevice::memoryTypeIndex(uint32_t memoryTypeBits, StorageMode storageMode) const {
	auto index = findMemoryType(memoryTypeBits, storageMode, CPUCacheMode::DefaultCache);
	if (index == SIZE_MAX) {
		return std::nullopt;
	}
	return static_cast<uint32_t>(index);
};

uint64_t Indium::PrivateDevice::maxBufferLength() const {
	VkPhysicalDeviceVulkan11Properties vk11Props {};
	vk11Props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
	VkPhysicalDeviceVulkan13Properties vk13Props {};
	vk13Props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES;
	vk11Props.pNext = &vk13Props;
	VkPhysicalDeviceProperties2 props {};
	props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	props.pNext = &vk11Props;
	DynamicVK::vkGetPhysicalDeviceProperties2(_physicalDevice, &props);

	uint64_t deviceLocalHeap = 0;
	uint64_t anyHeap = 0;
	for (uint32_t i = 0; i < _memoryProperties.memoryHeapCount; ++i) {
		const auto& heap = _memoryProperties.memoryHeaps[i];
		anyHeap = std::max<uint64_t>(anyHeap, heap.size);
		if ((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
			deviceLocalHeap = std::max<uint64_t>(deviceLocalHeap, heap.size);
		}
	}

	return std::min({
		static_cast<uint64_t>(vk13Props.maxBufferSize),
		static_cast<uint64_t>(vk11Props.maxMemoryAllocationSize),
		deviceLocalHeap != 0 ? deviceLocalHeap : anyHeap,
	});
};

Indium::Size Indium::PrivateDevice::maxThreadsPerThreadgroup() const {
	const auto& limits = _properties.limits;
	auto axis = [&](uint32_t size) -> size_t {
		return std::min({ size, limits.maxComputeWorkGroupInvocations, 1024u });
	};
	return { axis(limits.maxComputeWorkGroupSize[0]), axis(limits.maxComputeWorkGroupSize[1]), axis(limits.maxComputeWorkGroupSize[2]) };
};

size_t Indium::PrivateDevice::maxThreadgroupMemoryLength() const {
	return _properties.limits.maxComputeSharedMemorySize;
};

uint64_t Indium::PrivateDevice::recommendedMaxWorkingSetSize() const {
	uint64_t deviceLocal = 0;
	uint64_t all = 0;
	bool hasDeviceLocal = false;

	for (uint32_t i = 0; i < _memoryProperties.memoryHeapCount; ++i) {
		const auto& heap = _memoryProperties.memoryHeaps[i];

		all += heap.size;

		if ((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
			hasDeviceLocal = true;
			deviceLocal += heap.size;
		}
	}

	if (!(_features & Feature::MemoryBudget)) {
		return hasDeviceLocal ? deviceLocal : all;
	}

	VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProperties {};
	budgetProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;

	VkPhysicalDeviceMemoryProperties2 properties2 {};
	properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
	properties2.pNext = &budgetProperties;

	DynamicVK::vkGetPhysicalDeviceMemoryProperties2(_physicalDevice, &properties2);

	uint64_t budget = 0;

	for (uint32_t i = 0; i < _memoryProperties.memoryHeapCount; ++i) {
		// A budget is required to be non-zero for every heap the device reports,
		// but a driver that leaves one at zero must not be allowed to shrink the
		// answer, so only non-zero budgets contribute.
		if (budgetProperties.heapBudget[i] == 0) {
			continue;
		}

		if (hasDeviceLocal && (_memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) {
			continue;
		}

		budget += budgetProperties.heapBudget[i];
	}

	// A driver that advertised the extension but reported no budget at all must
	// not make the answer zero, which an application would read as "allocate
	// nothing".
	return (budget != 0) ? budget : (hasDeviceLocal ? deviceLocal : all);
}

std::shared_ptr<Indium::CommandQueue> Indium::PrivateDevice::newCommandQueue() {
	ensureLogicalDevice();
	return std::make_shared<PrivateCommandQueue>(shared_from_this());
};

VkResult Indium::PrivateDevice::createGraphicsPipeline(const VkGraphicsPipelineCreateInfo& info, VkPipeline* pipeline) {
	VkResult result = DynamicVK::vkCreateGraphicsPipelines(_device, _pipelineCache->handle(), 1, &info, nullptr, pipeline);
	if (result == VK_SUCCESS) {
		_pipelineCache->noteChanged();
	}
	return result;
};

VkResult Indium::PrivateDevice::createComputePipeline(const VkComputePipelineCreateInfo& info, VkPipeline* pipeline) {
	VkResult result = DynamicVK::vkCreateComputePipelines(_device, _pipelineCache->handle(), 1, &info, nullptr, pipeline);
	if (result == VK_SUCCESS) {
		_pipelineCache->noteChanged();
	}
	return result;
};

std::shared_ptr<Indium::RenderPipelineState> Indium::PrivateDevice::newRenderPipelineState(const RenderPipelineDescriptor& descriptor) {
	ensureLogicalDevice();
	return std::make_shared<PrivateRenderPipelineState>(shared_from_this(), descriptor);
};

std::shared_ptr<Indium::RenderPipelineState> Indium::PrivateDevice::newTileRenderPipelineState(const TileRenderPipelineDescriptor& descriptor) {
	ensureLogicalDevice();
	return std::make_shared<PrivateTileRenderPipelineState>(shared_from_this(), descriptor);
};

std::shared_ptr<Indium::RenderPipelineState> Indium::PrivateDevice::newRenderPipelineState(const MeshRenderPipelineDescriptor& descriptor) {
	ensureLogicalDevice();
	return std::make_shared<PrivateRenderPipelineState>(shared_from_this(), descriptor);
};

std::shared_ptr<Indium::ComputePipelineState> Indium::PrivateDevice::newComputePipelineState(const ComputePipelineDescriptor& descriptor, PipelineOption options, std::shared_ptr<ComputePipelineReflection> reflection) {
	ensureLogicalDevice();
	// The reflection options only ask for argument information, which every function carries
	// (Function::argumentInfo); they do not change the pipeline.
	constexpr auto reflectionOptions = static_cast<size_t>(PipelineOption::ArgumentInfo | PipelineOption::BufferTypeInfo);
	if ((static_cast<size_t>(options) & ~reflectionOptions) != 0) {
		throw std::invalid_argument("unsupported compute pipeline option");
	}
	return std::make_shared<PrivateComputePipelineState>(shared_from_this(), descriptor);
};

std::shared_ptr<Indium::ComputePipelineState> Indium::PrivateDevice::newComputePipelineState(std::shared_ptr<Function> computeFunction, PipelineOption options, std::shared_ptr<ComputePipelineReflection> reflection) {
	return newComputePipelineState(ComputePipelineDescriptor { computeFunction }, options, reflection);
};

std::shared_ptr<Indium::Buffer> Indium::PrivateDevice::newBuffer(size_t length, ResourceOptions options) {
	ensureLogicalDevice();
	return std::make_shared<PrivateBuffer>(shared_from_this(), length, options);
};

std::shared_ptr<Indium::Buffer> Indium::PrivateDevice::newBuffer(const void* pointer, size_t length, ResourceOptions options) {
	ensureLogicalDevice();
	return std::make_shared<PrivateBuffer>(shared_from_this(), pointer, length, options);
};

bool Indium::PrivateDevice::supportsBufferNoCopy() const {
	return !!(_features & Feature::ExternalMemoryHost);
};

std::shared_ptr<Indium::Buffer> Indium::PrivateDevice::newBufferNoCopy(void* pointer, size_t length, ResourceOptions options, std::function<void(void*, size_t)> deallocator) {
	const auto storageMode = static_cast<StorageMode>((static_cast<size_t>(options) >> 4) & 0xf);
	if (pointer == nullptr || length == 0 || (storageMode != StorageMode::Shared && storageMode != StorageMode::Managed)) {
		return nullptr;
	}
	ensureLogicalDevice();

	if (supportsBufferNoCopy() && !_bufferNoCopyImportDisabled) {
		try {
			return std::make_shared<PrivateBuffer>(shared_from_this(), pointer, length, options, deallocator, PrivateBuffer::NoCopy {});
		} catch (const std::runtime_error&) {
			// the device cannot import this memory: use a copy instead
		}
	}

	// The memory cannot be imported (the device or the driver does not do it, or wants a bigger alignment than
	// a page): the buffer gets memory of its own and the caller's bytes are copied back and forth around command
	// buffers. That differs from real no-copy memory in that the two are only in step between a commit and the
	// completion of a command buffer, so say so, once.
	static std::once_flag warned;
	std::call_once(warned, [] {
		fprintf(stderr, "Indium: this device cannot import the memory of a no-copy buffer; a copy is used and kept in step "
			"with the caller's memory when command buffers are committed and when they complete\n");
	});
	try {
		return std::make_shared<PrivateBuffer>(shared_from_this(), pointer, length, options, std::move(deallocator), PrivateBuffer::NoCopyShadow {});
	} catch (const std::runtime_error&) {
		return nullptr;
	}
};

void Indium::PrivateDevice::addShadowBuffer(PrivateBuffer* buffer) {
	std::scoped_lock lock(_shadowMutex);
	_shadowBuffers.push_back(buffer);
};

void Indium::PrivateDevice::removeShadowBuffer(PrivateBuffer* buffer) {
	std::scoped_lock lock(_shadowMutex);
	_shadowBuffers.erase(std::remove(_shadowBuffers.begin(), _shadowBuffers.end(), buffer), _shadowBuffers.end());
};

void Indium::PrivateDevice::syncShadowBuffers(bool toDevice) {
	std::scoped_lock lock(_shadowMutex);
	for (auto buffer: _shadowBuffers) {
		if (toDevice) {
			buffer->syncShadowToDevice();
		} else {
			buffer->syncShadowFromDevice();
		}
	}
};

void Indium::PrivateDevice::clearMemory(const MemoryPool::Allocation& allocation, uint32_t memoryTypeIndex, VkBuffer buffer) {
	const auto flags = memoryProperties().memoryTypes[memoryTypeIndex].propertyFlags;
	if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
		void* mapped = _memoryPool.map(device(), allocation);
		if (!mapped) {
			throw std::runtime_error("Failed to map new memory");
		}
		std::memset(mapped, 0, allocation.size);
		if (!(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
			auto range = MemoryPool::flushRange(allocation, 0, allocation.size, properties().limits.nonCoherentAtomSize);
			if (DynamicVK::vkFlushMappedMemoryRanges(device(), 1, &range) != VK_SUCCESS) {
				throw std::runtime_error("Failed to flush new memory");
			}
		}
		return;
	}

	// nothing can run on the GPU, so nothing can read the memory either
	if (oneshotCommandPool() == VK_NULL_HANDLE) {
		return;
	}

	std::unique_lock poolLock(oneshotCommandPoolMutex());

	VkCommandBufferAllocateInfo allocateInfo {};
	allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocateInfo.commandPool = oneshotCommandPool();
	allocateInfo.commandBufferCount = 1;
	VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
	if (DynamicVK::vkAllocateCommandBuffers(device(), &allocateInfo, &commandBuffer) != VK_SUCCESS) {
		throw std::runtime_error("Failed to clear new memory");
	}

	VkCommandBufferBeginInfo beginInfo {};
	beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	DynamicVK::vkBeginCommandBuffer(commandBuffer, &beginInfo);
	DynamicVK::vkCmdFillBuffer(commandBuffer, buffer, 0, VK_WHOLE_SIZE, 0);
	VkMemoryBarrier barrier {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	DynamicVK::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
	DynamicVK::vkEndCommandBuffer(commandBuffer);

	VkFenceCreateInfo fenceInfo {};
	fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	VkFence fence = VK_NULL_HANDLE;
	VkResult result = DynamicVK::vkCreateFence(device(), &fenceInfo, nullptr, &fence);
	if (result == VK_SUCCESS) {
		VkSubmitInfo submitInfo {};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &commandBuffer;
		{
			std::lock_guard queueLock(graphicsQueueMutex());
			result = DynamicVK::vkQueueSubmit(graphicsQueue(), 1, &submitInfo, fence);
		}
		if (result == VK_SUCCESS) {
			result = DynamicVK::vkWaitForFences(device(), 1, &fence, VK_TRUE, UINT64_MAX);
		}
		DynamicVK::vkDestroyFence(device(), fence, nullptr);
	}
	DynamicVK::vkFreeCommandBuffers(device(), oneshotCommandPool(), 1, &commandBuffer);
	noteVulkanFailure(result, "clearing new memory");
	// on a lost device nothing on the GPU reads the memory any more, and the host can't
	if (result != VK_SUCCESS && !deviceLost()) {
		throw std::runtime_error("Failed to clear new memory");
	}
};

size_t Indium::PrivateDevice::findMemoryType(uint32_t memoryTypeBits, StorageMode storageMode, CPUCacheMode cacheMode) const {
	return chooseMemoryType(memoryProperties(), memoryTypeBits, storageMode, cacheMode);
};

VkRenderPass Indium::PrivateDevice::acquireRenderPass(const VkRenderPassCreateInfo& info, bool& deviceOwned) {
	auto key = renderPassKey(info);
	std::unique_lock lock(_renderPassMutex, std::defer_lock);

	if (key) {
		lock.lock();
		auto found = _renderPasses.find(*key);
		if (found != _renderPasses.end()) {
			deviceOwned = true;
			return found->second;
		}
		// bound the cache; further distinct descriptions get render passes of their own
		if (_renderPasses.size() >= maxCachedRenderPasses) {
			key.reset();
			lock.unlock();
		}
	}

	VkRenderPass renderPass = VK_NULL_HANDLE;
	if (DynamicVK::vkCreateRenderPass(device(), &info, nullptr, &renderPass) != VK_SUCCESS) {
		throw std::runtime_error("Failed to create a render pass");
	}

	deviceOwned = key.has_value();
	if (key) {
		_renderPasses.emplace(*key, renderPass);
	}
	return renderPass;
};

std::shared_ptr<Indium::Buffer> Indium::PrivateDevice::fallbackBuffer() {
	std::scoped_lock lock(_fallbackMutex);
	if (!_fallbackBuffer) {
		std::vector<char> zeros(fallbackBufferSize, 0);
		_fallbackBuffer = newBuffer(zeros.data(), zeros.size(), ResourceOptions::StorageModeShared);
	}
	return _fallbackBuffer;
};

std::shared_ptr<Indium::SamplerState> Indium::PrivateDevice::fallbackSampler() {
	std::scoped_lock lock(_fallbackMutex);
	if (!_fallbackSampler) {
		_fallbackSampler = newSamplerState(SamplerDescriptor {});
	}
	return _fallbackSampler;
};

Indium::PrivateLibrary::FunctionInfoMap Indium::functionInfosFromTranslation(const Iridium::OutputInfo& outputInfo) {
	return functionInfosFromIridium(outputInfo);
};

std::shared_ptr<Indium::Library> Indium::PrivateDevice::newLibrary(const void* data, size_t length, std::string* errorMessage) {
	ensureLogicalDevice();
	Iridium::LibraryInfo metalLibraryInfo;
	std::string inspectError;
	if (!Iridium::inspect(data, length, metalLibraryInfo, &inspectError)) {
		if (errorMessage) *errorMessage = inspectError;
		return nullptr;
	}

	// The module depends on nothing but the library's bytes (function constants are specialization constants
	// of the module and are applied per function), so a library seen before, by this process or an earlier
	// one, is not translated again. nullptr: Iridium could not translate it, which is reported here instead of
	// as an abort() in vkCreateShaderModule.
	auto entry = TranslationStore::shared().translate(data, length, errorMessage);
	if (!entry) {
		return nullptr;
	}

	auto functionInfos = functionInfosFromIridium(entry->outputInfo);
	// a library of visible functions only has no entry point, and Vulkan has no module without one, so it comes with
	// no module (its functions are linked into the entry functions of their library that call them)
	bool hasEntryPoint = std::any_of(functionInfos.begin(), functionInfos.end(), [](const auto& function) {
		return function.second.functionType != FunctionType::Visible;
	});
	// a pipeline may translate a function again with the functions it links, from this library's bytes
	bool linking = metalLibraryInfo.dynamic || !metalLibraryInfo.imports.empty() || std::any_of(functionInfos.begin(), functionInfos.end(), [](const auto& function) {
		return function.second.functionType == FunctionType::Visible || function.second.callsThroughAddresses || !function.second.externalFunctions.empty();
	});
	bool meshEntries = std::any_of(functionInfos.begin(), functionInfos.end(), [](const auto& function) {
		return function.second.functionType == FunctionType::Object || function.second.functionType == FunctionType::Mesh;
	});
	std::unordered_map<std::string, std::vector<uint32_t>> entryPointWords;
	const uint32_t ordered = stageIOFeatureBit(StageIOFeature::PixelInterlock) | stageIOFeatureBit(StageIOFeature::SampleInterlock);
	const bool orderedEntries = functionInfos.size() > 1 && (spirvDeclaredStageIOFeatures(
		reinterpret_cast<const uint32_t*>(entry->spirv.data()), entry->spirv.size() / sizeof(uint32_t)) & ordered) != 0;
	if (meshEntries || orderedEntries) {
		// A Vulkan module shares its mesh topology and memory model across entry points.
		for (auto& [name, function]: functionInfos) {
			if (function.functionType == FunctionType::Visible) continue;
			Iridium::OutputInfo outputInfo;
			size_t size = 0;
			std::string error;
			std::unique_ptr<void, decltype(&std::free)> module(
				Iridium::translateEntryWithStageInRegionBuffer(data, length, name, size, outputInfo, &error), std::free);
			if (!module) {
				if (errorMessage) *errorMessage = "The entry point '" + name + "' could not be translated: " + error;
				return nullptr;
			}
			auto singleEntryInfos = functionInfosFromIridium(outputInfo);
			function = std::move(singleEntryInfos.at(name));
			const auto* words = static_cast<const uint32_t*>(module.get());
			entryPointWords.emplace(name, std::vector<uint32_t>(words, words + size / sizeof(uint32_t)));
		}
	}
	auto library = hasEntryPoint
		? std::make_shared<PrivateLibrary>(shared_from_this(), reinterpret_cast<const char*>(entry->spirv.data()), entry->spirv.size(),
			std::move(functionInfos), std::move(entryPointWords), true)
		: std::make_shared<PrivateLibrary>(shared_from_this(), nullptr, 0, std::move(functionInfos));
	if (linking || meshEntries) {
		auto bytes = static_cast<const uint8_t*>(data);
		library->setAir(std::make_shared<const std::vector<uint8_t>>(bytes, bytes + length));
	}
	library->setMetalLibraryInfo(std::move(metalLibraryInfo));
	return library;
};

std::shared_ptr<Indium::Library> Indium::PrivateDevice::newLibrary(const void* spirv, size_t length, const LibraryReflection& reflection, std::string* errorMessage) {
	ensureLogicalDevice();
	// TODO: cache translated libraries
	std::string ignored;

	if (!errorMessage) {
		errorMessage = &ignored;
	}

	auto fail = [errorMessage](const std::string& reason) -> std::shared_ptr<Library> {
		*errorMessage = reason;
		return nullptr;
	};

	// Metal makes a library with no functions of a source with no entry point, and Vulkan has no module
	// without one, so such a library comes with no module.
	if (!spirv && length == 0 && reflection.functions.empty()) {
		*errorMessage = "";
		return std::make_shared<PrivateLibrary>(shared_from_this(), nullptr, 0, PrivateLibrary::FunctionInfoMap {});
	}

	// Reject malformed input here, where the reason can still name the module.
	if (!spirv) {
		return fail("no SPIR-V data");
	}

	if (length < sizeof(uint32_t) * 5) {
		return fail("SPIR-V module is " + std::to_string(length) + " bytes, shorter than the 5-word header");
	}

	if (length % sizeof(uint32_t) != 0) {
		return fail("SPIR-V module is " + std::to_string(length) + " bytes, which is not a whole number of words");
	}

	uint32_t magic;
	memcpy(&magic, spirv, sizeof(magic));

	if (magic != 0x07230203) {
		// 0x03022307 is this number with the bytes the other way round, which is
		// a module this host cannot consume.
		char magicText[16];
		snprintf(magicText, sizeof(magicText), "0x%08x", magic);
		return fail(std::string("SPIR-V magic number is ") + magicText + ", expected 0x07230203");
	}

	PrivateLibrary::FunctionInfoMap functionInfos;
	std::unordered_map<std::string, std::vector<uint32_t>> entryPointWords;

	if (reflection.functions.empty()) {
		return fail("reflection describes no functions");
	}

	// the header is checked above, so what can fail is an instruction stream that is not one
	auto spirvScan = scanSpirv(spirv, length);
	if (!spirvScan) {
		return fail("SPIR-V module is malformed");
	}
	std::unordered_map<std::string, SpirvScan> entryPointScans;
	for (const auto& [name, module]: reflection.entryPointModules) {
		auto function = reflection.functions.find(name);
		if (function == reflection.functions.end()) {
			return fail("a separate entry-point module names unknown function '" + name + "'");
		}
		auto scanned = scanSpirv(module.data(), module.size());
		auto stage = spirvExecutionModelForFunctionType(function->second.functionType);
		if (!scanned || scanned->entryPoints.count({ stage, name }) == 0) {
			return fail("the separate module for function '" + name + "' is malformed or has no matching entry point");
		}
		std::vector<uint32_t> words(module.size() / sizeof(uint32_t));
		if (!module.empty()) memcpy(words.data(), module.data(), words.size() * sizeof(uint32_t));
		entryPointWords.emplace(name, std::move(words));
		entryPointScans.emplace(name, std::move(*scanned));
	}

	for (const auto& [name, functionReflection]: reflection.functions) {
		if (name.empty()) {
			return fail("reflection describes a function with no name");
		}

		// The stage decides the descriptor set layout, the shader stage flags
		// and whether a compute pipeline can be made at all, and a kernel
		// described as a vertex function dispatches against a layout that does
		// not exist. FunctionType::Invalid is what a producer that left the
		// field alone gets, so it is the one to catch.
		if (functionReflection.functionType != FunctionType::Vertex &&
			functionReflection.functionType != FunctionType::PostTessellationVertex &&
			functionReflection.functionType != FunctionType::Fragment &&
			functionReflection.functionType != FunctionType::Kernel &&
			functionReflection.functionType != FunctionType::Object &&
			functionReflection.functionType != FunctionType::Mesh) {
			return fail("function '" + name + "' has a stage indium cannot bind resources for");
		}
		if (functionReflection.functionType == FunctionType::PostTessellationVertex) {
			if (functionReflection.patchType == PatchType::None) {
				return fail("post-tessellation vertex function '" + name + "' has no patch topology");
			}
			if (functionReflection.patchControlPointCount > 32) {
				return fail("post-tessellation vertex function '" + name + "' has more than 32 control points");
			}
		} else if (functionReflection.patchType != PatchType::None || functionReflection.patchControlPointCount != 0
			|| functionReflection.patchIDPatchLocation || functionReflection.instanceIDPatchLocation
			|| functionReflection.baseInstancePatchLocation) {
			return fail("non-tessellation function '" + name + "' has patch reflection");
		}

		// A name that is not in the module cannot be a pipeline's pName, and
		// pipeline creation abort()s when Vulkan refuses it. A name in a
		// well-formed module is a NUL-terminated literal, so looking for the
		// bytes cannot miss one; it does not prove the name is an entry point,
		// which is why the header still calls that the producer's job.
		std::string nameWithTerminator = name;
		nameWithTerminator += '\0';

		auto moduleBegin = static_cast<const char*>(spirv);
		auto moduleEnd = moduleBegin + length;

		if (entryPointWords.count(name) == 0
			&& std::search(moduleBegin, moduleEnd, nameWithTerminator.begin(), nameWithTerminator.end()) == moduleEnd) {
			return fail("function '" + name + "' does not occur in the module");
		}

		auto& functionInfo = functionInfos[name];
		functionInfo.functionType = functionReflection.functionType;
		functionInfo.usesResourceHeap = functionReflection.usesResourceHeap;
		functionInfo.patchType = functionReflection.patchType;
		functionInfo.patchControlPointCount = functionReflection.patchControlPointCount;
		functionInfo.patchIDPatchLocation = functionReflection.patchIDPatchLocation;
		functionInfo.instanceIDPatchLocation = functionReflection.instanceIDPatchLocation;
		functionInfo.baseInstancePatchLocation = functionReflection.baseInstancePatchLocation;
		const SpirvScan& functionSpirvScan = entryPointScans.count(name) != 0
			? entryPointScans.at(name) : *spirvScan;

		// One descriptor binding number per resource in the set, so a producer
		// that numbers two of them the same gets a set layout Vulkan rejects.
		std::unordered_set<size_t> usedInternalIndices;

		for (const auto& binding: functionReflection.bindings) {
			if (static_cast<size_t>(binding.type) > static_cast<size_t>(BindingType::InputAttachment)) {
				return fail("function '" + name + "' has a binding of an unknown type");
			}

			if (binding.type == BindingType::InputAttachment) {
				if (functionReflection.functionType != FunctionType::Fragment) {
					return fail("function '" + name + "' is not a fragment function and has an input attachment binding");
				}
				// Metal has eight color attachments; the render pass cannot hold more
				if (binding.index >= 8) {
					return fail("function '" + name + "' reads color attachment " + std::to_string(binding.index) + ", and there are eight");
				}
			}

			if (static_cast<size_t>(binding.textureAccessType) > static_cast<size_t>(TextureAccessType::Fetch)) {
				return fail("function '" + name + "' has a binding with an unknown texture access type");
			}

			if (binding.arrayLength == 0) {
				return fail("function '" + name + "' has a binding that is an array of no elements");
			}
			if ((binding.resourceArray || binding.arrayLength > 1) && ((binding.type != BindingType::Texture && binding.type != BindingType::Sampler)
				|| binding.index > std::numeric_limits<size_t>::max() - binding.arrayLength)) {
				return fail("function '" + name + "' has an array of " + std::to_string(binding.arrayLength) + " at index " + std::to_string(binding.index) + ", which is not one of textures or samplers");
			}

			if (binding.type == BindingType::Sampler && binding.index == std::numeric_limits<size_t>::max()) {
				// The address-buffer walk indexes embeddedSamplerStates with this
				// and nothing checks it, so an out-of-range value is a read past
				// the end of the vector.
				if (binding.embeddedSamplerIndex >= functionReflection.embeddedSamplers.size()) {
					return fail("function '" + name + "' has a binding using embedded sampler " + std::to_string(binding.embeddedSamplerIndex) + ", of " + std::to_string(functionReflection.embeddedSamplers.size()));
				}
			}

			if (binding.type == BindingType::Texture || binding.type == BindingType::Sampler || binding.type == BindingType::InputAttachment) {
				auto inserted = usedInternalIndices.insert(binding.internalIndex);

				if (!inserted.second) {
					return fail("function '" + name + "' has two bindings at descriptor binding " + std::to_string(binding.internalIndex));
				}
			}

			functionInfo.bindings.push_back(binding);
		}

		{
			std::unordered_set<size_t> bufferIndices;
			std::unordered_set<size_t> blockMembers;
			// the address block is a uniform buffer of 8-byte addresses
			const size_t maxBlockMembers = _properties.limits.maxUniformBufferRange / sizeof(uint64_t);
			bool hasPointerMembers = false;
			for (const auto& argumentBuffer: functionReflection.argumentBuffers) {
				for (const auto& member: argumentBuffer.members) {
					hasPointerMembers = hasPointerMembers || member.kind == ArgumentBufferMemberKind::Pointer;
				}
			}
			for (const auto& binding: functionReflection.bindings) {
				if (binding.type != BindingType::Buffer) {
					continue;
				}
				bufferIndices.insert(binding.index);
				if (hasPointerMembers && !binding.addressBlockMember) {
					return fail("function '" + name + "' has argument buffers with pointer members, so its buffer " + std::to_string(binding.index) + " has to say which member of the address block it is");
				}
				if (binding.addressBlockMember && *binding.addressBlockMember >= maxBlockMembers) {
					return fail("function '" + name + "' has its buffer " + std::to_string(binding.index) + " at member " + std::to_string(*binding.addressBlockMember) + " of the address block, which holds " + std::to_string(maxBlockMembers) + " addresses on this device");
				}
				if (binding.addressBlockMember && !blockMembers.insert(*binding.addressBlockMember).second) {
					return fail("function '" + name + "' has two buffers at member " + std::to_string(*binding.addressBlockMember) + " of the address block");
				}
			}

			std::unordered_set<size_t> argumentBufferIndices;
			for (const auto& argumentBuffer: functionReflection.argumentBuffers) {
				const std::string where = "argument buffer '" + argumentBuffer.name + "' of function '" + name + "'";

				// one whose memory the function reads is the Buffer binding at its index as well
				const bool hasBuffer = std::any_of(functionReflection.bindings.begin(), functionReflection.bindings.end(), [&](const BindingDescriptor& binding) {
					return binding.type == BindingType::Buffer && binding.index == argumentBuffer.index;
				});
				if (argumentBuffer.readsMemory && !hasBuffer) {
					return fail(where + " reads its memory, but the function has no buffer at its index " + std::to_string(argumentBuffer.index));
				}
				if (!argumentBuffer.readsMemory && !bufferIndices.insert(argumentBuffer.index).second) {
					return fail(where + " is at buffer index " + std::to_string(argumentBuffer.index) + ", which another buffer has");
				}
				if (argumentBuffer.readsMemory && !argumentBufferIndices.insert(argumentBuffer.index).second) {
					return fail(where + " is at buffer index " + std::to_string(argumentBuffer.index) + ", which another buffer has");
				}

				if (argumentBuffer.alignment == 0 || (argumentBuffer.alignment & (argumentBuffer.alignment - 1)) != 0) {
					return fail(where + " has an alignment of " + std::to_string(argumentBuffer.alignment) + ", which is not a power of two");
				}

				// the ids an array member owns, as [first, end), of every member so far
				std::map<size_t, size_t> idRanges;
				// and the bytes, which have to lie inside the encoded length
				std::map<size_t, size_t> byteRanges;

				for (const auto& member: argumentBuffer.members) {
					if (static_cast<size_t>(member.kind) > static_cast<size_t>(ArgumentBufferMemberKind::Data)) {
						return fail(where + " has a member of an unknown kind");
					}
					if (member.arrayLength == 0) {
						return fail(where + " has the member '" + member.name + "' with no elements");
					}
					if (member.id > std::numeric_limits<size_t>::max() - member.arrayLength) {
						return fail(where + " has the member '" + member.name + "' with ids that do not fit");
					}
					if (static_cast<size_t>(member.textureAccessType) > static_cast<size_t>(TextureAccessType::Fetch)) {
						return fail(where + " has the member '" + member.name + "' with an unknown texture access type");
					}

					auto next = idRanges.lower_bound(member.id);
					if ((next != idRanges.end() && next->first < member.id + member.arrayLength)
						|| (next != idRanges.begin() && std::prev(next)->second > member.id)) {
						return fail(where + " has the member '" + member.name + "' with ids that another member has");
					}
					idRanges.emplace(member.id, member.id + member.arrayLength);

					if (member.byteSize == 0 || member.arrayLength > std::numeric_limits<size_t>::max() / member.byteSize) {
						return fail(where + " has the member '" + member.name + "' with a byte size that does not fit");
					}
					const size_t bytes = member.arrayLength * member.byteSize;
					if (member.offset > argumentBuffer.encodedLength || bytes > argumentBuffer.encodedLength - member.offset) {
						return fail(where + " has the member '" + member.name + "' at bytes " + std::to_string(member.offset) + " to " + std::to_string(member.offset + bytes) + ", outside its encoded length of " + std::to_string(argumentBuffer.encodedLength));
					}
					auto nextBytes = byteRanges.lower_bound(member.offset);
					if ((nextBytes != byteRanges.end() && nextBytes->first < member.offset + bytes)
						|| (nextBytes != byteRanges.begin() && std::prev(nextBytes)->second > member.offset)) {
						return fail(where + " has the member '" + member.name + "' at bytes that another member has");
					}
					byteRanges.emplace(member.offset, member.offset + bytes);

					if (!functionReflection.usesResourceHeap &&
						(member.kind == ArgumentBufferMemberKind::Texture || member.kind == ArgumentBufferMemberKind::Sampler)) {
						if (!usedInternalIndices.insert(member.internalIndex).second) {
							return fail(where + " has the member '" + member.name + "' at descriptor binding " + std::to_string(member.internalIndex) + ", which another binding has");
						}
					} else if (member.kind == ArgumentBufferMemberKind::Pointer && member.arrayLength != 1) {
						return fail(where + " has the pointer member '" + member.name + "' with " + std::to_string(member.arrayLength) + " elements, and a pointer member is one");
					} else if (member.kind == ArgumentBufferMemberKind::Data) {
						// Data has no descriptor or address-block binding to validate.
					} else if (!member.addressBlockMember) {
						// read from the argument buffer's memory
					} else if (*member.addressBlockMember >= maxBlockMembers) {
						return fail(where + " has the pointer member '" + member.name + "' at member " + std::to_string(*member.addressBlockMember) + " of the address block, which holds " + std::to_string(maxBlockMembers) + " addresses on this device");
					} else if (!blockMembers.insert(*member.addressBlockMember).second) {
						return fail(where + " has the pointer member '" + member.name + "' at member " + std::to_string(*member.addressBlockMember) + " of the address block, which another buffer has");
					}

				}

				functionInfo.argumentBuffers.push_back(argumentBuffer);

				// a descriptor of another type than the module's image is a GPU fault, not an error Vulkan reports
				const auto entryIt = functionSpirvScan.entryPoints.find({ spirvExecutionModelForFunctionType(functionReflection.functionType), name });
				for (const auto& member: argumentBuffer.members) {
					if (functionReflection.usesResourceHeap || member.kind != ArgumentBufferMemberKind::Texture || member.internalIndex > std::numeric_limits<uint32_t>::max()) {
						continue;
					}
					const auto key = static_cast<uint32_t>(member.internalIndex);
					const SpirvImageType* image = nullptr;
					if (entryIt != functionSpirvScan.entryPoints.end()) {
						if (auto found = entryIt->second.images.find(key); found != entryIt->second.images.end()) {
							image = &found->second;
						}
					}
					if (!image && functionSpirvScan.version < 0x00010400u) {
						if (auto found = functionSpirvScan.moduleImages.find(key); found != functionSpirvScan.moduleImages.end()) {
							image = &found->second;
						}
					}
					if (!image) {
						continue;
					}
					const bool storage = member.textureAccessType != TextureAccessType::Sample && member.textureAccessType != TextureAccessType::Fetch;
					if ((image->dim == 5) != member.texelBuffer || (image->sampled != 0 && (image->sampled == 2) != storage)) {
						return fail(where + " has the member '" + member.name + "' described as " + (storage ? "a storage " : "a sampled ") + (member.texelBuffer ? "texel buffer" : "image") + ", and the module declares " + (image->sampled == 2 ? "a storage " : "a sampled ") + (image->dim == 5 ? "texel buffer" : "image") + " at descriptor binding " + std::to_string(member.internalIndex));
					}
				}
			}

			functionInfo.resourceArrayUnavailableReason = unsupportedResourceArrays(*this, functionInfo, name, functionSpirvScan);
		}

		functionInfo.embeddedSamplers = functionReflection.embeddedSamplers;

		{
			std::set<std::pair<ArgumentKind, size_t>> seenArguments;
			const uint32_t execModel = spirvExecutionModelForFunctionType(functionReflection.functionType);
			const auto entryIt = functionSpirvScan.entryPoints.find({ execModel, name });
			const SpirvEntryPoint* entry = entryIt != functionSpirvScan.entryPoints.end() ? &entryIt->second : nullptr;

			for (const auto& argument: functionReflection.arguments) {
				if (static_cast<size_t>(argument.kind) > static_cast<size_t>(ArgumentKind::ThreadgroupMemory)) {
					return fail("function '" + name + "' has an argument of an unknown kind");
				}
				if (argument.kind == ArgumentKind::VertexInput && functionReflection.functionType != FunctionType::Vertex) {
					return fail("function '" + name + "' is not a vertex function and has a vertex input argument");
				}
				if (argument.kind == ArgumentKind::ThreadgroupMemory && functionReflection.functionType != FunctionType::Kernel
					&& functionReflection.functionType != FunctionType::Object) {
					return fail("function '" + name + "' has a threadgroup memory argument outside a kernel or object function");
				}
				if (!seenArguments.emplace(argument.kind, argument.index).second) {
					return fail("function '" + name + "' has two arguments of the same kind with index " + std::to_string(argument.index));
				}

				ArgumentInfo resolved = argument;
				if (resolved.typeName.empty()) {
					if (resolved.kind == ArgumentKind::VertexInput && entry && resolved.index <= std::numeric_limits<uint32_t>::max()) {
						if (auto type = entry->inputTypes.find(static_cast<uint32_t>(resolved.index)); type != entry->inputTypes.end()) {
							resolved.typeName = type->second;
						}
					} else if (resolved.kind == ArgumentKind::Texture) {
						// Several bindings can share a Metal texture index: a cube texture is sampled as a cube and
						// fetched as a 2D array, say. The argument is declared as the type the texture is used as,
						// not as one of the images a fetch reads it through, so the bindings that do not fetch go first.
						std::vector<const BindingDescriptor*> candidates;
						for (const auto& binding: functionReflection.bindings) {
							if (binding.type == BindingType::Texture && binding.index == resolved.index) {
								candidates.push_back(&binding);
							}
						}
						std::stable_partition(candidates.begin(), candidates.end(), [](const BindingDescriptor* binding) {
							return binding->textureAccessType != TextureAccessType::Fetch;
						});
						for (const auto* binding: candidates) {
							if (binding->internalIndex > std::numeric_limits<uint32_t>::max()) {
								continue;
							}
							const auto key = static_cast<uint32_t>(binding->internalIndex);
							const SpirvImageType* image = nullptr;
							if (entry) {
								if (auto found = entry->images.find(key); found != entry->images.end()) {
									image = &found->second;
								}
							}
							// a module before SPIR-V 1.4 does not list its resources in the entry point's interface
							if (!image && functionSpirvScan.version < 0x00010400u) {
								if (auto found = functionSpirvScan.moduleImages.find(key); found != functionSpirvScan.moduleImages.end()) {
									image = &found->second;
								}
							}
							if (image) {
								resolved.typeName = formatSpirvTextureTypeName(*image, *binding);
								if (!resolved.typeName.empty()) {
									break;
								}
							}
						}
					}
				}
				functionInfo.arguments.push_back(std::move(resolved));
			}
		}

		{
			std::unordered_set<std::string> interfaceNames;
			for (const auto& field: functionReflection.stageInterface) {
				if (!interfaceNames.insert(field.name).second) {
					return fail("function '" + name + "' lists the varying '" + field.name + "' twice");
				}
			}
			functionInfo.stageInterface = functionReflection.stageInterface;
		}

		{
			std::unordered_set<size_t> indices;
			std::unordered_set<std::string> names;
			std::unordered_set<uint32_t> specializationIDs;
			for (const auto& constant: functionReflection.functionConstants) {
				if (static_cast<size_t>(constant.type) > static_cast<size_t>(FunctionConstantType::ULong)) {
					return fail("function '" + name + "' has a function constant of an unknown type");
				}
				if (!indices.insert(constant.index).second || !names.insert(constant.name).second) {
					return fail("function '" + name + "' has two function constants with index " + std::to_string(constant.index) + " or name '" + constant.name + "'");
				}
				if (constant.componentSpecializationIDs.size() > 3) {
					return fail("function '" + name + "' has a function constant with more than 4 components");
				}
				std::vector<uint32_t> ids { constant.specializationID, constant.definedSpecializationID };
				ids.insert(ids.end(), constant.componentSpecializationIDs.begin(), constant.componentSpecializationIDs.end());
				for (auto id: ids) {
					if (!specializationIDs.insert(id).second) {
						return fail("function '" + name + "' uses specialization ID " + std::to_string(id) + " for two function constants");
					}
					if ((functionReflection.functionType == FunctionType::Kernel
						|| functionReflection.functionType == FunctionType::Object
						|| functionReflection.functionType == FunctionType::Mesh) && id < 3) {
						return fail("function '" + name + "' uses specialization ID " + std::to_string(id) + ", which carries the threadgroup size, for a function constant");
					}
				}
			}
			functionInfo.functionConstants = functionReflection.functionConstants;

			if (functionReflection.gridSizeSpecializationIDs) {
				if (functionReflection.functionType != FunctionType::Kernel) {
					return fail("function '" + name + "' is not a kernel and has grid size specialization IDs");
				}
				for (auto id: *functionReflection.gridSizeSpecializationIDs) {
					if (id < 3) {
						return fail("function '" + name + "' uses specialization ID " + std::to_string(id) + ", which carries the threadgroup size, for the grid size");
					}
					if (!specializationIDs.insert(id).second) {
						return fail("function '" + name + "' uses specialization ID " + std::to_string(id) + " for the grid size and for another constant");
					}
				}
				functionInfo.gridSizeSpecializationIDs = functionReflection.gridSizeSpecializationIDs;
			}

			if (auto id = functionReflection.numSamplesSpecializationID) {
				if (functionReflection.functionType != FunctionType::Fragment) {
					return fail("function '" + name + "' is not a fragment function and has a sample count specialization ID");
				}
				if (!specializationIDs.insert(*id).second) {
					return fail("function '" + name + "' uses specialization ID " + std::to_string(*id) + " for the sample count and for another constant");
				}
				functionInfo.numSamplesSpecializationID = id;
			}

			if (auto imageblock = functionReflection.imageblock) {
				if (functionReflection.functionType != FunctionType::Kernel || imageblock->sampleLength == 0
					|| imageblock->storageElementSize == 0) {
					return fail("function '" + name + "' has invalid explicit imageblock reflection");
				}
				for (auto id: { imageblock->widthSpecializationID, imageblock->heightSpecializationID, imageblock->wordCountSpecializationID }) {
					if (id < 3 || !specializationIDs.insert(id).second) {
						return fail("function '" + name + "' reuses an explicit imageblock specialization ID");
					}
				}
				functionInfo.imageblock = imageblock;
			}
			functionInfo.implicitImageblock = functionReflection.implicitImageblock;
			functionInfo.fragmentImageblock = functionReflection.fragmentImageblock;
			functionInfo.tileAttachments = functionReflection.tileAttachments;

			if (auto flags = functionReflection.textureFlags) {
				// the two vectors are 16 bytes each, inside the range, and do not overlap; Vulkan wants whole words
				const uint32_t vectorBytes = 16;
				const auto inside = [&](uint32_t offset) {
					return offset % 4 == 0 && offset >= flags->pushConstantOffset
						&& offset - flags->pushConstantOffset <= flags->pushConstantSize
						&& flags->pushConstantSize - (offset - flags->pushConstantOffset) >= vectorBytes;
				};
				if (flags->pushConstantOffset % 4 != 0 || flags->pushConstantSize % 4 != 0 || !inside(flags->nullMaskOffset) || !inside(flags->srgbWriteMaskOffset)
					|| (flags->nullMaskOffset < flags->srgbWriteMaskOffset ? flags->srgbWriteMaskOffset - flags->nullMaskOffset : flags->nullMaskOffset - flags->srgbWriteMaskOffset) < vectorBytes) {
					return fail("function '" + name + "' has texture flags that do not fit its push constant range");
				}
				if (flags->pushConstantOffset + flags->pushConstantSize > properties().limits.maxPushConstantsSize) {
					return fail("function '" + name + "' has texture flags beyond the push constants the device allows");
				}
				functionInfo.textureFlags = flags;
			}

			if (!functionReflection.threadgroupArguments.empty() && functionReflection.functionType != FunctionType::Kernel
				&& functionReflection.functionType != FunctionType::Object) {
				return fail("function '" + name + "' is not a kernel or object function and has threadgroup memory arguments");
			}
			std::unordered_set<size_t> threadgroupIndices;
			for (const auto& argument: functionReflection.threadgroupArguments) {
				if (!threadgroupIndices.insert(argument.index).second) {
					return fail("function '" + name + "' has two threadgroup memory arguments with index " + std::to_string(argument.index));
				}
				if (argument.elementSize == 0) {
					return fail("function '" + name + "' has a threadgroup memory argument with elements of size 0");
				}
				if (argument.specializationID < 3) {
					return fail("function '" + name + "' uses specialization ID " + std::to_string(argument.specializationID) + ", which carries the threadgroup size, for a threadgroup memory argument");
				}
				if (!specializationIDs.insert(argument.specializationID).second) {
					return fail("function '" + name + "' uses specialization ID " + std::to_string(argument.specializationID) + " for a threadgroup memory argument and for another constant");
				}
			}
			functionInfo.threadgroupArguments = functionReflection.threadgroupArguments;
			functionInfo.staticThreadgroupMemoryLength = functionReflection.staticThreadgroupMemoryLength;
		}

		if (functionReflection.maxTotalThreadsPerThreadgroup && functionReflection.functionType != FunctionType::Kernel
			&& functionReflection.functionType != FunctionType::Object && functionReflection.functionType != FunctionType::Mesh) {
			return fail("function '" + name + "' has a threadgroup size limit but is not a kernel, object or mesh function");
		}
		if (functionReflection.staticThreadgroupMemoryLength && functionReflection.functionType != FunctionType::Kernel
			&& functionReflection.functionType != FunctionType::Object && functionReflection.functionType != FunctionType::Mesh) {
			return fail("function '" + name + "' has static threadgroup memory but is not a kernel, object or mesh function");
		}
		functionInfo.maxTotalThreadsPerThreadgroup = functionReflection.maxTotalThreadsPerThreadgroup;
		if (functionReflection.maxTotalThreadgroupsPerMeshGrid && functionReflection.functionType != FunctionType::Object) {
			return fail("function '" + name + "' is not an object function and has a mesh grid limit");
		}
		if (functionReflection.meshSharedMemoryLength && functionReflection.functionType != FunctionType::Mesh) {
			return fail("function '" + name + "' is not a mesh function and has mesh shared memory");
		}
		if ((functionReflection.payloadMemoryLength == 0) != (functionReflection.payloadMemoryAlignment == 0)) {
			return fail("function '" + name + "' has an incomplete payload layout");
		}
		if (functionReflection.payloadMemoryLength && functionReflection.functionType != FunctionType::Object
			&& functionReflection.functionType != FunctionType::Mesh) {
			return fail("function '" + name + "' is not an object or mesh function and has a payload layout");
		}
		functionInfo.maxTotalThreadgroupsPerMeshGrid = functionReflection.maxTotalThreadgroupsPerMeshGrid;
		functionInfo.payloadMemoryLength = functionReflection.payloadMemoryLength;
		functionInfo.payloadMemoryAlignment = functionReflection.payloadMemoryAlignment;
		functionInfo.meshSharedMemoryLength = functionReflection.meshSharedMemoryLength;

		// The translation in library.cpp turns an unrecognised enum value into a
		// sampler state that works but is not the one that was asked for, so
		// catch out-of-range values while the entry they came from is known.
		for (size_t i = 0; i < functionReflection.embeddedSamplers.size(); ++i) {
			const auto& sampler = functionReflection.embeddedSamplers[i];

			const SamplerEnum enums[] = {
				{ "widthAddressMode", static_cast<size_t>(sampler.widthAddressMode), static_cast<size_t>(EmbeddedSamplerDescriptor::AddressMode::ClampToBorderColor) },
				{ "heightAddressMode", static_cast<size_t>(sampler.heightAddressMode), static_cast<size_t>(EmbeddedSamplerDescriptor::AddressMode::ClampToBorderColor) },
				{ "depthAddressMode", static_cast<size_t>(sampler.depthAddressMode), static_cast<size_t>(EmbeddedSamplerDescriptor::AddressMode::ClampToBorderColor) },
				{ "magnificationFilter", static_cast<size_t>(sampler.magnificationFilter), static_cast<size_t>(EmbeddedSamplerDescriptor::Filter::Linear) },
				{ "minificationFilter", static_cast<size_t>(sampler.minificationFilter), static_cast<size_t>(EmbeddedSamplerDescriptor::Filter::Linear) },
				{ "mipmapFilter", static_cast<size_t>(sampler.mipmapFilter), static_cast<size_t>(EmbeddedSamplerDescriptor::MipFilter::Linear) },
				{ "compareFunction", static_cast<size_t>(sampler.compareFunction), static_cast<size_t>(EmbeddedSamplerDescriptor::CompareFunction::Never) },
				{ "borderColor", static_cast<size_t>(sampler.borderColor), static_cast<size_t>(EmbeddedSamplerDescriptor::BorderColor::OpaqueWhite) },
			};

			for (const auto& samplerEnum: enums) {
				if (samplerEnum.value > samplerEnum.maximum) {
					return fail("function '" + name + "' embedded sampler " + std::to_string(i) + " has an out-of-range " + samplerEnum.field);
				}
			}
		}
	}

	for (const auto& [name, function]: functionInfos) {
		if (((function.functionType == FunctionType::Object || function.functionType == FunctionType::Mesh)
			|| !entryPointWords.empty()) && entryPointWords.count(name) == 0) {
			return fail("function '" + name + "' has no separate entry-point module");
		}
	}

	// A module may ask for float controls (mslc does, on its entry points) that the device cannot give. Vulkan refuses
	// the pipeline of such an entry point, so the library is refused here, where the module is known. Judged by the
	// module's own execution modes: Iridium never sets this one, so libraries made from AIR are not affected.
	{
		std::vector<uint32_t> words(length / sizeof(uint32_t));
		memcpy(words.data(), spirv, length);
		auto unsupported = unsupportedSignedZeroInfNanPreserve(words.data(), words.size(), _signedZeroInfNanPreserve);
		if (!unsupported.empty()) {
			return fail(unsupported);
		}
		for (const auto& [name, module]: entryPointWords) {
			unsupported = unsupportedSignedZeroInfNanPreserve(module.data(), module.size(), _signedZeroInfNanPreserve);
			if (!unsupported.empty()) {
				return fail(unsupported);
			}
		}
	}

	*errorMessage = "";

	// The module bytes are only needed for the vkCreateShaderModule inside
	// this constructor, which copies them, so the caller's buffer is not ours
	// to free and does not have to outlive the call.
	try {
		return std::make_shared<PrivateLibrary>(shared_from_this(), static_cast<const char*>(spirv), length,
			functionInfos, std::move(entryPointWords), reflection.metalTextureLodQueries);
	} catch (const std::runtime_error& error) {
		return fail(error.what());
	}
};

std::shared_ptr<Indium::Texture> Indium::PrivateDevice::newTexture(const TextureDescriptor& descriptor) {
	ensureLogicalDevice();
	if (descriptor.textureType == TextureType::eTextureBuffer) {
		// a texture buffer without a buffer of the caller's gets one of its own
		size_t length = textureBufferLength(descriptor);
		auto buffer = length != 0 ? newBuffer(length, descriptor.resourceOptions) : nullptr;
		return buffer ? buffer->newTexture(descriptor, 0, length) : nullptr;
	}
	return std::make_shared<ConcreteTexture>(shared_from_this(), descriptor);
};

// Decided from the physical device's extensions alone, so asking does not create the logical device.
// VK_EXT_external_memory_dma_buf needs VK_KHR_external_memory_fd. The other
// dependencies of both extensions are core in Vulkan 1.3, which Indium requires.
bool Indium::PrivateDevice::supportsDMABufImport() const {
	const auto needed = Feature::ExternalMemoryFD | Feature::ExternalMemoryDMABuf | Feature::ImageDRMFormatModifier;
	return (_features & needed) == needed;
};

std::shared_ptr<Indium::Texture> Indium::PrivateDevice::newTextureWithDMABuf(const TextureDescriptor& descriptor, int fd, uint64_t offset, uint64_t bytesPerRow) {
	ensureLogicalDevice();
	if (fd < 0 || !supportsDMABufImport()) {
		return nullptr;
	}
	ConcreteTexture::DMABufImport import { fd, offset, bytesPerRow };
	try {
		return std::make_shared<ConcreteTexture>(shared_from_this(), descriptor, &import);
	} catch (const std::runtime_error&) {
		return nullptr;
	}
};

std::shared_ptr<Indium::Texture> Indium::PrivateDevice::newVulkanPeerTextureWithExport(const TextureDescriptor& descriptor, std::string* error)
{
	if (error) {
		error->clear();
	}
	const auto storageMode = static_cast<StorageMode>((static_cast<size_t>(descriptor.resourceOptions) >> 4) & 0xf);
	constexpr auto maximumDimension = std::numeric_limits<uint32_t>::max();
	if (storageMode != StorageMode::Private || descriptor.textureType != TextureType::e2D ||
		descriptor.depth != 1 || descriptor.arrayLength != 1 || descriptor.sampleCount != 1 ||
		descriptor.mipmapLevelCount != 1 || !descriptor.width || !descriptor.height ||
		descriptor.width > maximumDimension || descriptor.height > maximumDimension ||
		(descriptor.usage & TextureUsage::PixelFormatView) != TextureUsage::Unknown) {
		if (error) {
			*error = "The descriptor is not a private single-plane linear texture";
		}
		return nullptr;
	}
	if (!supportsDMABufExport()) {
		if (error) {
			*error = "The device does not support DMA-BUF and SYNC_FD export";
		}
		return nullptr;
	}
	ensureLogicalDevice();
	try {
		return std::make_shared<ConcreteTexture>(shared_from_this(), descriptor,
			nullptr, nullptr, nullptr, ConcreteTexture::PeerExport::LinearDMA);
	} catch (const std::runtime_error& failure) {
		if (error) {
			*error = failure.what();
		}
		return nullptr;
	}
}

std::shared_ptr<Indium::Texture> Indium::PrivateDevice::newVulkanPeerTextureWithDMABuf(
	const TextureDescriptor& descriptor, int fd, uint64_t offset, uint64_t bytesPerRow)
{
	const auto storageMode = static_cast<StorageMode>((static_cast<size_t>(descriptor.resourceOptions) >> 4) & 0xf);
	const auto pixelBytes = pixelFormatToByteCount(descriptor.pixelFormat);
	constexpr auto maximumDimension = std::numeric_limits<uint32_t>::max();
	if (fd < 0 || !supportsDMABufExport() || storageMode != StorageMode::Private ||
		!pixelBytes || !descriptor.width || !descriptor.height ||
		descriptor.width > maximumDimension || descriptor.height > maximumDimension) {
		return nullptr;
	}
	const uint64_t rowBytes = static_cast<uint64_t>(descriptor.width) * pixelBytes;
	constexpr auto maximumOffset = std::numeric_limits<uint64_t>::max();
	if (bytesPerRow < rowBytes || offset > maximumOffset - rowBytes ||
		descriptor.height - 1 > (maximumOffset - offset - rowBytes) / bytesPerRow) {
		return nullptr;
	}
	ensureLogicalDevice();
	ConcreteTexture::DMABufImport import { fd, offset, bytesPerRow, true };
	try {
		return std::make_shared<ConcreteTexture>(shared_from_this(), descriptor, &import);
	} catch (const std::runtime_error&) {
		return nullptr;
	}
}

std::shared_ptr<Indium::ArgumentEncoder> Indium::PrivateDevice::newArgumentEncoder(const std::vector<ArgumentEncoderMember>& members) {
	std::map<size_t, ArgumentEncoderMember> byID;
	for (const auto& member: members) {
		if (member.arrayLength == 0 || member.id > std::numeric_limits<size_t>::max() - member.arrayLength || !byID.emplace(member.id, member).second) {
			return nullptr;
		}
	}
	if (byID.empty()) {
		return nullptr;
	}

	ArgumentBufferInfo info;
	info.name = "argument descriptors";
	size_t nextID = 0;
	for (const auto& [id, member]: byID) {
		// an array owns the ids up to its end, and the next member may not start inside it
		if (id < nextID) {
			return nullptr;
		}
		nextID = id + member.arrayLength;
	}

	// QUIRK: the layout follows the order the members are given in, not their index order: for descriptors listed as
	// ids 2, 0, 1 the slot of id 2 comes first. Not documented. Evidence: black-box observation of
	// newArgumentEncoderWithArguments: on an Apple M2, macOS 27.3. Test: argument-encoder's dispatch.cpp, "a
	// descriptor encoder lays its members out in the order they are listed".
	for (const auto& member: members) {
		const size_t id = member.id;
		const size_t elementSize = member.kind == ArgumentBufferMemberKind::Data ? member.byteSize : sizeof(uint64_t);
		const size_t alignment = member.kind == ArgumentBufferMemberKind::Data ? member.alignment : sizeof(uint64_t);
		if (elementSize == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 ||
			info.encodedLength > std::numeric_limits<uint32_t>::max() - (alignment - 1) ||
			member.arrayLength > (std::numeric_limits<uint32_t>::max() - info.encodedLength) / elementSize) {
			return nullptr;
		}
		info.encodedLength = (info.encodedLength + alignment - 1) & ~(alignment - 1);
		info.alignment = std::max(info.alignment, alignment);

		ArgumentBufferMember out;
		out.name = "id " + std::to_string(id);
		out.kind = member.kind;
		out.id = id;
		out.arrayLength = member.arrayLength;
		out.offset = info.encodedLength;
		out.byteSize = elementSize;
		info.members.push_back(std::move(out));
		info.encodedLength += member.arrayLength * elementSize;
	}
	info.encodedLength = (info.encodedLength + info.alignment - 1) & ~(info.alignment - 1);
	return std::make_shared<PrivateArgumentEncoder>(shared_from_this(), std::move(info));
};

bool Indium::PrivateDevice::supportsArgumentBuffersTier2() {
	ensureLogicalDevice();
	return argumentBuffersTier2ForResourceHeap(resourceHeap().layout() != VK_NULL_HANDLE);
};

std::shared_ptr<Indium::SamplerState> Indium::PrivateDevice::newSamplerState(const SamplerDescriptor& descriptor) {
	ensureLogicalDevice();
	return std::make_shared<PrivateSamplerState>(shared_from_this(), descriptor);
};

std::shared_ptr<Indium::DepthStencilState> Indium::PrivateDevice::newDepthStencilState(const DepthStencilDescriptor& descriptor) {
	ensureLogicalDevice();
	return std::make_shared<PrivateDepthStencilState>(shared_from_this(), descriptor);
};

std::shared_ptr<Indium::Event> Indium::PrivateDevice::newEvent() {
	ensureLogicalDevice();
	return std::make_shared<PrivateEvent>(std::make_shared<EventCore>(shared_from_this()));
};

std::shared_ptr<Indium::SharedEvent> Indium::PrivateDevice::newSharedEvent() {
	ensureLogicalDevice();
	return std::make_shared<PrivateSharedEvent>(std::make_shared<EventCore>(shared_from_this(), supportsEventSharing()));
};

std::shared_ptr<Indium::SharedEvent> Indium::PrivateDevice::newSharedEvent(const std::shared_ptr<SharedEventHandle>& handle) {
	auto privateHandle = std::dynamic_pointer_cast<PrivateSharedEventHandle>(handle);
	if (!privateHandle || privateHandle->core()->device().get() != this) {
		return nullptr;
	}
	return std::make_shared<PrivateSharedEvent>(privateHandle->core());
};

// imports the event of a descriptor and closes it when that fails; Example (#bybylang): fn import(fd) { if can_share { try { return Event(fd) } }; close(fd); nil }
std::shared_ptr<Indium::SharedEvent> Indium::PrivateDevice::newSharedEventWithDescriptor(int descriptor) {
	if (descriptor < 0) {
		return nullptr;
	}
	if (supportsEventSharing()) {
		ensureLogicalDevice();
		try {
			return std::make_shared<PrivateSharedEvent>(std::make_shared<EventCore>(shared_from_this(), true, descriptor));
		} catch (const std::runtime_error&) {
			// not a semaphore of this GPU and driver
		}
	}
	close(descriptor);
	return nullptr;
};

// asks Vulkan whether timeline semaphores go both out and in as descriptors; Example (#bybylang): fn can_share() { p = query(Timeline, OpaqueFd); p has Exportable and p has Importable }
bool Indium::PrivateDevice::supportsEventSharing() const {
	if (!(_features & Feature::ExternalSemaphoreFD) || !DynamicVK::vkGetPhysicalDeviceExternalSemaphoreProperties.isAvailable()) {
		return false;
	}

	VkSemaphoreTypeCreateInfo typeInfo {};
	typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkPhysicalDeviceExternalSemaphoreInfo info {};
	info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
	info.pNext = &typeInfo;
	info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
	VkExternalSemaphoreProperties properties {};
	properties.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
	DynamicVK::vkGetPhysicalDeviceExternalSemaphoreProperties(physicalDevice(), &info, &properties);
	const auto both = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
	return (properties.externalSemaphoreFeatures & both) == both;
};

std::shared_ptr<Indium::Fence> Indium::PrivateDevice::newFence() {
	ensureLogicalDevice();
	return std::make_shared<PrivateFence>(shared_from_this());
};

// Timestamp counters need what pipeline timing needs: timestamps from the graphics queue and a host-reset query pool.
std::vector<Indium::CounterSet> Indium::PrivateDevice::counterSets() const {
	if (!supportsPipelineTiming()) {
		return {};
	}
	return { CounterSet { counterSetTimestamp, { Counter { counterTimestamp } } } };
};

bool Indium::PrivateDevice::supportsCounterSampling(CounterSamplingPoint point) const {
	if (!supportsPipelineTiming()) {
		return false;
	}
	switch (point) {
		case CounterSamplingPoint::AtStageBoundary:
		case CounterSamplingPoint::AtDispatchBoundary:
		case CounterSamplingPoint::AtBlitBoundary:
			return true;
		// a draw is inside a render pass, where a query cannot be reset
		case CounterSamplingPoint::AtDrawBoundary:
		case CounterSamplingPoint::AtTileDispatchBoundary:
			return false;
	}
	return false;
};

std::shared_ptr<Indium::CounterSampleBuffer> Indium::PrivateDevice::newCounterSampleBuffer(const CounterSampleBufferDescriptor& descriptor, CounterSampleBufferFailure* failure) {
	auto fail = [&](CounterSampleBufferError error, std::string message) -> std::shared_ptr<CounterSampleBuffer> {
		if (failure) {
			failure->error = error;
			failure->message = std::move(message);
		}
		return nullptr;
	};

	// QUIRK: the sample count is limited to 4096 timestamps (32768 bytes), and a request outside 1...4096 or
	// without a counter set is an Invalid error. Not documented; the limit and the messages are what
	// the Apple GPU of a macOS 27.0.1 arm64 Mac reported (tier 2, black box); other GPUs may differ.
	// Test: counter_sample_buffer_errors
	static constexpr size_t maxSampleCount = 4096;

	if (descriptor.counterSetName != counterSetTimestamp) {
		return fail(CounterSampleBufferError::Invalid, "Invalid counter set size. Expecting 1 counter");
	}
	if (!supportsPipelineTiming()) {
		return fail(CounterSampleBufferError::Internal, "The device cannot sample timestamps");
	}
	if (descriptor.sampleCount == 0 || descriptor.sampleCount > maxSampleCount) {
		return fail(CounterSampleBufferError::Invalid, "Invalid sample buffer length: " + std::to_string(descriptor.sampleCount * sizeof(uint64_t)) + " B. Expected range: 8 -> " + std::to_string(maxSampleCount * sizeof(uint64_t)));
	}

	VkQueryPoolCreateInfo info {};
	info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	info.queryType = VK_QUERY_TYPE_TIMESTAMP;
	info.queryCount = static_cast<uint32_t>(descriptor.sampleCount);

	VkQueryPool pool = VK_NULL_HANDLE;
	auto result = DynamicVK::vkCreateQueryPool(device(), &info, nullptr, &pool);
	if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
		return fail(CounterSampleBufferError::OutOfMemory, "Not enough memory for the counter sample buffer");
	}
	if (result != VK_SUCCESS) {
		return fail(CounterSampleBufferError::Internal, "Cannot create the counter sample buffer");
	}

	// the samples read as zero until they are written
	DynamicVK::vkResetQueryPool(device(), pool, 0, info.queryCount);

	auto ticks = newBuffer(descriptor.sampleCount * sizeof(uint64_t), ResourceOptions::StorageModeShared);
	std::memset(ticks->contents(), 0, ticks->length());
	ticks->didModifyRange({ 0, ticks->length() });

	return std::make_shared<PrivateCounterSampleBuffer>(shared_from_this(), pool, descriptor.sampleCount, std::move(ticks));
};

bool Indium::PrivateDevice::sampleCalibratedTimestamps(uint64_t& hostNanoseconds, uint64_t& deviceTicks) {
	if (!_calibratedTimestamps || _timestampValidBits == 0 || !DynamicVK::vkGetCalibratedTimestampsEXT.isAvailable()) {
		return false;
	}
	VkCalibratedTimestampInfoEXT infos[2] {};
	infos[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
	infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
	infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
	infos[1].timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT;
	uint64_t values[2] = {};
	uint64_t deviation = 0;
	if (DynamicVK::vkGetCalibratedTimestampsEXT(device(), 2, infos, values, &deviation) != VK_SUCCESS) {
		return false;
	}
	const uint64_t mask = _timestampValidBits >= 64 ? ~0ull : ((1ull << _timestampValidBits) - 1);
	deviceTicks = values[0] & mask;
	hostNanoseconds = values[1];
	return true;
}

void Indium::PrivateDevice::sampleTimestamps(uint64_t* cpuTimestamp, uint64_t* gpuTimestamp) {
	uint64_t cpu = 0;
	uint64_t gpuTicks = 0;
	uint64_t gpu;
	if (sampleCalibratedTimestamps(cpu, gpuTicks)) {
		gpu = static_cast<uint64_t>(static_cast<double>(gpuTicks) * _properties.limits.timestampPeriod);
	} else {
		// The clocks cannot be correlated, so return the same host clock for both.
		timespec ts {};
		clock_gettime(CLOCK_MONOTONIC, &ts);
		cpu = gpu = static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
	}

	if (cpuTimestamp) {
		*cpuTimestamp = cpu;
	}
	if (gpuTimestamp) {
		*gpuTimestamp = gpu;
	}
};

std::shared_ptr<Indium::Device> Indium::createSystemDefaultDevice() {
	return globalDeviceList.empty() ? nullptr : globalDeviceList.front();
};

std::shared_ptr<Indium::Device> Indium::createSystemDefaultDevice(const std::string& preferredDevice) {
	if (!preferredDevice.empty()) {
		bool isIndex = std::all_of(preferredDevice.begin(), preferredDevice.end(), [](unsigned char c) { return std::isdigit(c); });
		if (isIndex) {
			size_t index = 0;
			try {
				index = std::stoul(preferredDevice);
			} catch (const std::out_of_range&) {
				index = SIZE_MAX;
			}
			if (index < globalDeviceList.size()) {
				return globalDeviceList[index];
			}
		} else {
			const auto lowercase = [](std::string string) {
				std::transform(string.begin(), string.end(), string.begin(), [](unsigned char c) { return std::tolower(c); });
				return string;
			};
			auto wanted = lowercase(preferredDevice);
			for (const auto& device: globalDeviceList) {
				if (lowercase(device->name()).find(wanted) != std::string::npos) {
					return device;
				}
			}
		}
	}
	return createSystemDefaultDevice();
};

std::vector<std::shared_ptr<Indium::Device>> Indium::copyAllDevices() {
	return std::vector<std::shared_ptr<Device>>(globalDeviceList.begin(), globalDeviceList.end());
};

void Indium::PrivateDevice::noteVulkanFailure(VkResult result, const char* call) {
	if (result != VK_ERROR_DEVICE_LOST || _deviceLost.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	fprintf(stderr, "indium: the Vulkan device was lost (%s returned VK_ERROR_DEVICE_LOST); command buffers that were not finished complete with an error\n", call);
	// a poller blocked on a semaphore that will never be signaled sees the loss now
	wakeupEventLoop();
};

void Indium::PrivateDevice::checkForLoss() {
	// Never waits for a lock: the caller may hold others that are taken after the queue's, and a check that is left out
	// is made up for by the next one.
	std::unique_lock lock(_lossCheckMutex, std::try_to_lock);
	if (!lock || deviceLost()) {
		return;
	}
	if (_lossCheckFence == VK_NULL_HANDLE) {
		VkFenceCreateInfo info {};
		info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		const auto created = DynamicVK::vkCreateFence(_device, &info, nullptr, &_lossCheckFence);
		if (created != VK_SUCCESS) {
			_lossCheckFence = VK_NULL_HANDLE;
			noteVulkanFailure(created, "vkCreateFence");
			return;
		}
	}
	if (_lossCheckPending) {
		const auto waited = DynamicVK::vkWaitForFences(_device, 1, &_lossCheckFence, VK_TRUE, 0);
		noteVulkanFailure(waited, "vkWaitForFences");
		if (waited != VK_SUCCESS) {
			// still behind other work, or lost
			return;
		}
		DynamicVK::vkResetFences(_device, 1, &_lossCheckFence);
		_lossCheckPending = false;
	}
	std::unique_lock queueLock(graphicsQueueMutex(), std::try_to_lock);
	if (!queueLock) {
		return;
	}
	const auto submitted = DynamicVK::vkQueueSubmit(graphicsQueue(), 0, nullptr, _lossCheckFence);
	_lossCheckPending = submitted == VK_SUCCESS;
	queueLock.unlock();
	noteVulkanFailure(submitted, "vkQueueSubmit");
};

VkResult Indium::PrivateDevice::waitSemaphore(VkSemaphore semaphore, uint64_t value, uint64_t timeoutNanoseconds) {
	VkSemaphoreWaitInfo info {};
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &semaphore;
	info.pValues = &value;

	auto interval = firstLossCheck;
	while (true) {
		const uint64_t part = std::min<uint64_t>(timeoutNanoseconds, std::chrono::nanoseconds(interval).count());
		const auto result = DynamicVK::vkWaitSemaphores(_device, &info, part);
		noteVulkanFailure(result, "vkWaitSemaphores");
		if (result != VK_TIMEOUT || part == timeoutNanoseconds) {
			return result;
		}
		if (timeoutNanoseconds != UINT64_MAX) {
			timeoutNanoseconds -= part;
		}
		checkForLoss();
		if (deviceLost()) {
			return VK_ERROR_DEVICE_LOST;
		}
		interval = std::min(interval * 2, longestLossCheckInterval);
	}
};

void Indium::PrivateDevice::pollEvents(uint64_t timeoutNanoseconds) {
	// this is held for the entire duration of the poll so we can
	// ensure we're the only one polling, which allows us to avoid
	// some extra logic to handle the case of multiple thread polling simultaneously
	std::unique_lock pollingLock(_pollingMutex);

	if (!_logicalDeviceCreated.load(std::memory_order_acquire)) {
		// nothing can complete before the Vulkan device exists, so wait for it to be created (by
		// someone else: polling alone does not create it), for wakeupEventLoop() or for the timeout
		std::unique_lock creationLock(_logicalDeviceMutex);
		auto ready = [this]() {
			return _logicalDeviceCreated.load(std::memory_order_acquire) || _wakeupBeforeCreation;
		};
		// a timeout too long to add to the current time is waited out like an infinite one
		if (timeoutNanoseconds > static_cast<uint64_t>(std::numeric_limits<int64_t>::max() / 2)) {
			_logicalDeviceCondition.wait(creationLock, ready);
		} else {
			_logicalDeviceCondition.wait_for(creationLock, std::chrono::nanoseconds(timeoutNanoseconds), ready);
		}
		if (_wakeupBeforeCreation) {
			_wakeupBeforeCreation = false;
			return;
		}
		if (!_logicalDeviceCreated.load(std::memory_order_acquire)) {
			return;
		}
	}

	std::unique_lock lock(_eventLoopMutex);

	const std::vector<VkSemaphore> semaphores = _eventLoopSemaphores;
	std::vector<uint64_t> values = _eventLoopWaitValues;
	values[0] = _wakeupsSeen + 1;
	const std::vector<std::function<void()>> callbacks = _eventLoopCallbacks;
	const uint64_t registrations = _eventLoopRegistrations.load(std::memory_order_seq_cst);

	lock.unlock();

	// Wait on one semaphore, never on all of them with VK_SEMAPHORE_WAIT_ANY_BIT: drivers built on Mesa's common
	// vk_sync code (lavapipe among them) implement wait-any over timeline semaphores as a loop of zero-timeout waits
	// until the deadline, which kept this thread busy in the kernel for as long as work was in flight. The one
	// semaphore is the oldest pending one when there is any (a queue completes its submissions in order, and every
	// ready one is collected below), else the wakeup semaphore. A wait on a pending semaphore is bounded by
	// pendingWaitLimit, so work on another queue, or a wakeup that comes during the wait, is still seen promptly; a
	// wakeup that no poll has seen yet ends the poll at once, as it does when the poll waits on the wakeup semaphore.
	const bool waitOnPending = semaphores.size() > 1;
	constexpr uint64_t pendingWaitLimit = 4ull * 1000 * 1000;
	if (waitOnPending) {
		uint64_t wakeups = 0;
		if (DynamicVK::vkGetSemaphoreCounterValue(_device, semaphores[0], &wakeups) == VK_SUCCESS && wakeups >= values[0]) {
			timeoutNanoseconds = 0;
		} else if (timeoutNanoseconds > pendingWaitLimit) {
			timeoutNanoseconds = pendingWaitLimit;
		}
	}

	// Once there has been no work for a while, the poll ends early to give the driver's free heap memory back.
	bool trimWhenIdle = false;
	const uint64_t commandBuffersBegun = _commandBuffersBegun.load(std::memory_order_relaxed);
	if (!waitOnPending && _workSinceHeapTrim && DynamicVK::mallocTrim) {
		const auto sinceTrim = std::chrono::steady_clock::now() - _lastHeapTrim;
		const auto wait = std::max<std::chrono::nanoseconds>(heapTrimIdleTime, heapTrimInterval - sinceTrim);
		if (timeoutNanoseconds > static_cast<uint64_t>(wait.count())) {
			timeoutNanoseconds = wait.count();
			trimWhenIdle = true;
		}
	}

	VkSemaphoreWaitInfo info {};
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &semaphores[waitOnPending ? 1 : 0];
	info.pValues = &values[waitOnPending ? 1 : 0];
	info.flags = 0;

	// Pairs with waitForSemaphore(), which counts its registration before it checks for blocked
	// pollers: with both sides sequentially consistent, either this poller sees the registration
	// and does not block on the stale list, or the registrant sees this poller and wakes it.
	const bool mayBlock = timeoutNanoseconds > 0;
	if (mayBlock) {
		_eventLoopBlockedPollers.fetch_add(1, std::memory_order_seq_cst);
		if (_eventLoopRegistrations.load(std::memory_order_seq_cst) != registrations) {
			timeoutNanoseconds = 0;
		}
	}

	// On a lost device nothing is waited for: every pending wait counts as reached below. With none pending the poll
	// still takes a while, so that a caller polling in a loop does not spin.
	VkResult result = VK_ERROR_DEVICE_LOST;
	if (!deviceLost()) {
		result = DynamicVK::vkWaitSemaphores(_device, &info, timeoutNanoseconds);
	} else if (!waitOnPending && timeoutNanoseconds > 0) {
		std::this_thread::sleep_for(std::chrono::nanoseconds(std::min<uint64_t>(timeoutNanoseconds, 10ull * 1000 * 1000)));
	}

	if (mayBlock) {
		_eventLoopBlockedPollers.fetch_sub(1, std::memory_order_seq_cst);
	}

	noteVulkanFailure(result, "vkWaitSemaphores");
	if (!waitOnPending) {
		_nextLossCheck = std::chrono::steady_clock::time_point::max();
	}
	if ((result == VK_TIMEOUT || deviceLost()) && !waitOnPending) {
		// timed out with no work pending and no wakeup
		if (trimWhenIdle && result == VK_TIMEOUT && _commandBuffersBegun.load(std::memory_order_relaxed) == commandBuffersBegun &&
		    _eventLoopRegistrations.load(std::memory_order_seq_cst) == registrations) {
			// the driver allocates on many threads, each with a heap of its own; on its own the C library returns free
			// memory only from the end of a heap
			DynamicVK::mallocTrim(0);
			_workSinceHeapTrim = false;
			_lastHeapTrim = std::chrono::steady_clock::now();
		}
		return;
	}
	if (waitOnPending && result == VK_TIMEOUT) {
		const auto now = std::chrono::steady_clock::now();
		if (_nextLossCheck == std::chrono::steady_clock::time_point::max()) {
			_lossCheckInterval = firstLossCheck;
			_nextLossCheck = now + _lossCheckInterval;
		} else if (now >= _nextLossCheck) {
			checkForLoss();
			_lossCheckInterval = std::min(_lossCheckInterval * 2, longestLossCheckInterval);
			_nextLossCheck = now + _lossCheckInterval;
		}
	}
	// otherwise check every pending semaphore: the one waited on may be done, and so may later ones (another queue)

	uint64_t wakeups = 0;
	if (DynamicVK::vkGetSemaphoreCounterValue(_device, semaphores[0], &wakeups) == VK_SUCCESS && wakeups > _wakeupsSeen) {
		_wakeupsSeen = wakeups;
	}

	std::vector<size_t> readyIndices;

	// now check which semaphores are ready
	// (excluding 0 because that's the special event loop wakeup semaphore)
	for (size_t i = 1; i < semaphores.size(); ++i) {
		uint64_t count = 0;

		if (!deviceLost()) {
			auto counted = DynamicVK::vkGetSemaphoreCounterValue(_device, semaphores[i], &count);
			if (counted != VK_SUCCESS) {
				noteVulkanFailure(counted, "vkGetSemaphoreCounterValue");
				if (!deviceLost()) {
					// a failure other than a lost device leaves nothing to go on
					abort();
				}
			}
		}

		if (deviceLost() || count >= values[i]) {
			readyIndices.push_back(i);
		}
	}

	if (!readyIndices.empty()) {
		// something finished: the time until a check starts again
		_nextLossCheck = std::chrono::steady_clock::time_point::max();
	}

	// note that we're the only ones allowed to remove elements from the vectors
	// and this method cannot be invoked concurrently by different threads,
	// so we assume that the front portions of the vectors (the portions we copied
	// earlier) remain the same.

	lock.lock();

	for (auto it = readyIndices.rbegin(); it != readyIndices.rend(); ++it) {
		_eventLoopSemaphores.erase(_eventLoopSemaphores.begin() + *it);
		_eventLoopWaitValues.erase(_eventLoopWaitValues.begin() + *it);
		_eventLoopCallbacks.erase(_eventLoopCallbacks.begin() + *it);
	}

	if (!readyIndices.empty()) {
		_workSinceHeapTrim = true;
	}

	lock.unlock();

	// now let's invoke callbacks for ready semaphores

	for (auto it = readyIndices.begin(); it != readyIndices.end(); ++it) {
		const auto& callback = callbacks[*it];

		if (!callback) {
			continue;
		}

		callback();
	}
};

void Indium::PrivateDevice::wakeupEventLoop() {
	if (!_logicalDeviceCreated.load(std::memory_order_acquire)) {
		std::unique_lock creationLock(_logicalDeviceMutex);
		if (!_logicalDeviceCreated.load(std::memory_order_relaxed)) {
			// there is no wakeup semaphore yet; wake a poller waiting for the device instead
			_wakeupBeforeCreation = true;
			_logicalDeviceCondition.notify_all();
			return;
		}
	}

	std::unique_lock lock(_eventLoopMutex);

	VkSemaphoreSignalInfo info {};
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
	info.semaphore = _eventLoopSemaphores[0];
	info.value = ++_wakeupsSignaled;
	DynamicVK::vkSignalSemaphore(_device, &info);
};

void Indium::PrivateDevice::waitForSemaphore(VkSemaphore semaphore, uint64_t targetValue, std::function<void()> callback) {
	{
		std::unique_lock lock(_eventLoopMutex);

		_eventLoopSemaphores.push_back(semaphore);
		_eventLoopWaitValues.push_back(targetValue);
		_eventLoopCallbacks.push_back(callback);
		_eventLoopRegistrations.fetch_add(1, std::memory_order_seq_cst);
	}

	// a poller that is blocked waits on a list without this semaphore; wake it so it starts
	// waiting on the new list (one that is not blocked yet will pick the semaphore up itself)
	if (_eventLoopBlockedPollers.load(std::memory_order_seq_cst) > 0) {
		wakeupEventLoop();
	}
};

// TODO: create a semaphore pool to avoid constantly creating and destroying semaphores

Indium::TimelineSemaphore Indium::PrivateDevice::getTimelineSemaphore() {
	VkSemaphoreTypeCreateInfo typeInfo {};
	typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;

	VkSemaphoreCreateInfo createInfo {};
	createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	createInfo.pNext = &typeInfo;

	VkSemaphore semaphore;
	if (DynamicVK::vkCreateSemaphore(device(), &createInfo, nullptr, &semaphore) != VK_SUCCESS) {
		// TODO
		abort();
	}

	return TimelineSemaphore {
		shared_from_this(),
		semaphore,
		0,
	};
};

void Indium::PrivateDevice::putTimelineSemaphore(const TimelineSemaphore& semaphore) {
	DynamicVK::vkDestroySemaphore(device(), semaphore.semaphore, nullptr);
};

std::shared_ptr<Indium::TimelineSemaphore> Indium::PrivateDevice::getWrappedTimelineSemaphore() {
	return std::shared_ptr<Indium::TimelineSemaphore>(new TimelineSemaphore(getTimelineSemaphore()), [](TimelineSemaphore* ptr) {
		ptr->device->putTimelineSemaphore(*ptr);
		delete ptr;
	});
};

Indium::BinarySemaphore Indium::PrivateDevice::getBinarySemaphore(bool exportable) {
	return getBinarySemaphore(exportable ? SemaphoreExportKind::OpaqueFd : SemaphoreExportKind::None);
};

Indium::BinarySemaphore Indium::PrivateDevice::getBinarySemaphore(SemaphoreExportKind exportKind) {
	if (exportKind != SemaphoreExportKind::None && !(_features & Feature::ExternalSemaphoreFD)) {
		throw std::runtime_error("Device does not support exportable semaphores");
	}

	VkSemaphoreCreateInfo createInfo {};
	createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

	VkExportSemaphoreCreateInfo exportInfo {};

	if (exportKind != SemaphoreExportKind::None) {
		exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
		exportInfo.handleTypes = exportKind == SemaphoreExportKind::SyncFd ? VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT : VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;

		createInfo.pNext = &exportInfo;
	}

	VkSemaphore semaphore;
	if (DynamicVK::vkCreateSemaphore(device(), &createInfo, nullptr, &semaphore) != VK_SUCCESS) {
		// TODO
		abort();
	}

	return BinarySemaphore { shared_from_this(), semaphore };
};

void Indium::PrivateDevice::putBinarySemaphore(const BinarySemaphore& semaphore) {
	DynamicVK::vkDestroySemaphore(device(), semaphore.semaphore, nullptr);
};

std::shared_ptr<Indium::BinarySemaphore> Indium::PrivateDevice::getWrappedBinarySemaphore(bool exportable) {
	return getWrappedBinarySemaphore(exportable ? SemaphoreExportKind::OpaqueFd : SemaphoreExportKind::None);
};

std::shared_ptr<Indium::BinarySemaphore> Indium::PrivateDevice::getWrappedBinarySemaphore(SemaphoreExportKind exportKind) {
	return std::shared_ptr<Indium::BinarySemaphore>(new BinarySemaphore(getBinarySemaphore(exportKind)), [](BinarySemaphore* ptr) {
		ptr->device->putBinarySemaphore(*ptr);
		delete ptr;
	});
};
