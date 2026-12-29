#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace Indium {
	// SPIR-V OpCapability operands checked when pipeline creation fails.
	namespace SpirvCapability {
		static constexpr uint32_t Float16 = 9;
		static constexpr uint32_t Float64 = 10;
		static constexpr uint32_t Int64 = 11;
		static constexpr uint32_t Int64Atomics = 12;
		static constexpr uint32_t Int16 = 22;
		static constexpr uint32_t ImageCubeArray = 34;
		static constexpr uint32_t SampleRateShading = 35;
		static constexpr uint32_t SampledCubeArray = 45;
		static constexpr uint32_t Int8 = 39;
		static constexpr uint32_t StorageImageReadWithoutFormat = 55;
		static constexpr uint32_t StorageImageWriteWithoutFormat = 56;
		static constexpr uint32_t StorageBuffer8BitAccess = 4448;
		static constexpr uint32_t UniformAndStorageBuffer8BitAccess = 4449;
		static constexpr uint32_t StoragePushConstant8 = 4450;
		static constexpr uint32_t MeshShadingEXT = 5283;
		static constexpr uint32_t Int64ImageEXT = 5016;
		static constexpr uint32_t VulkanMemoryModel = 5345;
		static constexpr uint32_t VulkanMemoryModelDeviceScope = 5346;
		static constexpr uint32_t DemoteToHelperInvocation = 5379;
	}

	// Device features corresponding to optional SPIR-V shader capabilities.
	struct ShaderCapabilityFeatures {
		bool storageBuffer8BitAccess = false;
		bool uniformAndStorageBuffer8BitAccess = false;
		bool storagePushConstant8 = false;
		bool shaderBufferInt64Atomics = false;
		bool shaderSharedInt64Atomics = false;
		bool shaderInt8 = false;
		bool shaderInt16 = false;
		bool shaderInt64 = false;
		bool shaderFloat64 = false;
		bool shaderFloat16 = false;
		bool meshShader = false;
		bool shaderImageInt64Atomics = false;
		bool shaderSubgroupExtendedTypes = false;
		bool shaderDemoteToHelperInvocation = false;
		bool sampleRateShading = false;
		bool imageCubeArray = false;
		bool fragmentStoresAndAtomics = false;
		bool vulkanMemoryModel = false;
		bool vulkanMemoryModelDeviceScope = false;
		bool quadOperationsInAllStages = false;
		VkShaderStageFlags subgroupStages = 0;
		VkSubgroupFeatureFlags subgroupOperations = 0;
	};

	inline const char* missingVulkanMemoryModel(const std::set<uint32_t>& capabilities, const ShaderCapabilityFeatures& features) {
		if (capabilities.count(SpirvCapability::VulkanMemoryModel) && !features.vulkanMemoryModel) return "vulkanMemoryModel";
		if (capabilities.count(SpirvCapability::VulkanMemoryModelDeviceScope) && !features.vulkanMemoryModelDeviceScope) {
			return "vulkanMemoryModelDeviceScope";
		}
		return nullptr;
	}

	// Returns human-readable descriptions of capabilities declared by a SPIR-V module that are
	// unconditionally unsupported by the device.
	inline std::vector<std::string> missingShaderCapabilities(const std::set<uint32_t>& capabilities, const ShaderCapabilityFeatures& features) {
		std::vector<std::string> missing;
		auto checkCapability = [&](uint32_t capability, bool supported, const char* description) {
			if (capabilities.count(capability) != 0 && !supported) {
				missing.emplace_back(description);
			}
		};

		checkCapability(SpirvCapability::StorageBuffer8BitAccess, features.storageBuffer8BitAccess,
			"StorageBuffer8BitAccess (requires Vulkan 1.2 storageBuffer8BitAccess)");
		checkCapability(SpirvCapability::UniformAndStorageBuffer8BitAccess, features.uniformAndStorageBuffer8BitAccess,
			"UniformAndStorageBuffer8BitAccess (requires Vulkan 1.2 uniformAndStorageBuffer8BitAccess)");
		checkCapability(SpirvCapability::StoragePushConstant8, features.storagePushConstant8,
			"StoragePushConstant8 (requires Vulkan 1.2 storagePushConstant8)");
		if (capabilities.count(SpirvCapability::Int64ImageEXT) == 0) {
			checkCapability(SpirvCapability::Int64Atomics,
				features.shaderBufferInt64Atomics || features.shaderSharedInt64Atomics,
				"Int64Atomics (requires shaderBufferInt64Atomics or shaderSharedInt64Atomics)");
		}
		checkCapability(SpirvCapability::Int64ImageEXT, features.shaderImageInt64Atomics,
			"Int64ImageEXT (requires shaderImageInt64Atomics)");
		checkCapability(SpirvCapability::Int8, features.shaderInt8, "Int8 (requires Vulkan 1.2 shaderInt8)");
		checkCapability(SpirvCapability::Int16, features.shaderInt16, "Int16 (requires shaderInt16)");
		checkCapability(SpirvCapability::Int64, features.shaderInt64, "Int64 (requires shaderInt64)");
		checkCapability(SpirvCapability::Float64, features.shaderFloat64, "Float64 (requires shaderFloat64)");
		checkCapability(SpirvCapability::Float16, features.shaderFloat16, "Float16 (requires Vulkan 1.2 shaderFloat16)");
		checkCapability(SpirvCapability::MeshShadingEXT, features.meshShader,
			"MeshShadingEXT (requires VK_EXT_mesh_shader taskShader and meshShader)");
		return missing;
	}

	inline std::string formatPipelineCreationFailure(const std::string& what, const std::set<uint32_t>& capabilities, const ShaderCapabilityFeatures& features) {
		auto missing = missingShaderCapabilities(capabilities, features);
		std::string partialNote;
		if (capabilities.count(SpirvCapability::Int64Atomics) != 0
			&& capabilities.count(SpirvCapability::Int64ImageEXT) == 0
			&& features.shaderBufferInt64Atomics != features.shaderSharedInt64Atomics) {
			if (!features.shaderBufferInt64Atomics) {
				partialNote = "shader declares Int64Atomics and device lacks Vulkan 1.2 shaderBufferInt64Atomics (fails if shader uses buffer 64-bit atomics)";
			} else {
				partialNote = "shader declares Int64Atomics and device lacks Vulkan 1.2 shaderSharedInt64Atomics (fails if shader uses shared 64-bit atomics)";
			}
		}

		if (missing.empty() && partialNote.empty()) {
			return "Failed to create " + what;
		}
		if (missing.empty()) {
			return "Failed to create " + what + ": " + partialNote;
		}
		std::string joined;
		for (size_t i = 0; i < missing.size(); ++i) {
			if (i > 0) {
				joined += ", ";
			}
			joined += missing[i];
		}
		std::string result = "Failed to create " + what + ": shader requires unsupported device capability: " + joined;
		if (!partialNote.empty()) {
			result += "; " + partialNote;
		}
		return result;
	}
}
