// Copyright (C) 2026 Lubos Dolezel

#include "helper-edge.hpp"
#include "../air-authored-test.hpp"
#include "quad-arith.h"
#include "quad-votes.h"
#include "interpolant.h"

#include <indium/dynamic-vk.hpp>

namespace {

struct Disabled {
	VkSubgroupFeatureFlags operations = 0;
	VkShaderStageFlags stages = 0;
	bool extendedTypes = false;
	bool demote = false;
	bool sampleRateShading = false;
};

Disabled disabled;
PFN_vkGetPhysicalDeviceProperties2 getProperties;
PFN_vkGetPhysicalDeviceFeatures2 getFeatures;

VKAPI_ATTR void VKAPI_CALL propertiesWithoutFeatures(VkPhysicalDevice device, VkPhysicalDeviceProperties2* properties) {
	getProperties(device, properties);
	for (auto* next = static_cast<VkBaseOutStructure*>(properties->pNext); next; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) {
			auto* subgroup = reinterpret_cast<VkPhysicalDeviceSubgroupProperties*>(next);
			subgroup->supportedOperations &= ~disabled.operations;
			subgroup->supportedStages &= ~disabled.stages;
		}
	}
}

VKAPI_ATTR void VKAPI_CALL featuresWithoutFeatures(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
	getFeatures(device, features);
	if (disabled.sampleRateShading) features->features.sampleRateShading = VK_FALSE;
	for (auto* next = static_cast<VkBaseOutStructure*>(features->pNext); next; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES && disabled.extendedTypes) {
			reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(next)->shaderSubgroupExtendedTypes = VK_FALSE;
		}
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES && disabled.demote) {
			reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(next)->shaderDemoteToHelperInvocation = VK_FALSE;
		}
	}
}

// These devices are not in Indium's device list, so finit() does not release what each keeps for itself; a device
// left alive crashes NVIDIA's driver when the process exits.
std::vector<std::shared_ptr<Indium::PrivateDevice>> maskedDevices;

std::shared_ptr<Indium::PrivateDevice> maskedDevice(AirTest::Device& gpu, Disabled mask) {
	using namespace Indium;
	auto& properties = DynamicVK::vkGetPhysicalDeviceProperties2;
	auto& features = DynamicVK::vkGetPhysicalDeviceFeatures2;
	if (!properties.resolve() || !features.resolve()) throw std::runtime_error("Vulkan feature query is unavailable");
	getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(properties.pointer);
	getFeatures = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(features.pointer);
	struct Restore {
		~Restore() {
			DynamicVK::vkGetPhysicalDeviceProperties2.pointer = reinterpret_cast<void*>(getProperties);
			DynamicVK::vkGetPhysicalDeviceFeatures2.pointer = reinterpret_cast<void*>(getFeatures);
		}
	} restore;
	disabled = mask;
	properties.pointer = reinterpret_cast<void*>(propertiesWithoutFeatures);
	features.pointer = reinterpret_cast<void*>(featuresWithoutFeatures);
	auto real = std::dynamic_pointer_cast<PrivateDevice>(gpu.device);
	auto device = std::make_shared<PrivateDevice>(real->physicalDevice());
	(void)device->device();
	maskedDevices.push_back(device);
	return device;
}

template<typename MakePipeline>
void refused(const char* feature, MakePipeline make) {
	try {
		make();
	} catch (const std::exception& error) {
		if (std::string(error.what()).find(feature) == std::string::npos) throw;
		std::printf("PASS refusal names %s\n", feature);
		return;
	}
	throw std::runtime_error(std::string("Pipeline accepted without ") + feature);
}

void render(Indium::Device& device, const std::shared_ptr<Indium::Library>& library, const char* name,
	const std::shared_ptr<Indium::Library>& vertexLibrary) {
	Indium::RenderPipelineDescriptor descriptor {};
	descriptor.vertexFunction = vertexLibrary->newFunction("vs");
	descriptor.fragmentFunction = library->newFunction(name);
	descriptor.colorAttachments.emplace_back().pixelFormat = Indium::PixelFormat::RGBA32Float;
	device.newRenderPipelineState(descriptor);
}

constexpr char quadBallot[] = R"(
declare i1 @air.quad_any(i1)

define <4 x float> @quad_ballot() {
  %any = call i1 @air.quad_any(i1 true)
  %value = uitofp i1 %any to float
  %color = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %value, i32 0
  ret <4 x float> %color
}

!air.fragment = !{!0}
!0 = !{ptr @quad_ballot, !1, !2}
!1 = !{!3}
!2 = !{}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
)";

constexpr char helperWithDiscard[] = R"(
declare i1 @air.simd_is_helper_thread()
declare void @air.discard_fragment()

define <4 x float> @helper_discard() {
entry:
  %helper = call i1 @air.simd_is_helper_thread()
  br i1 %helper, label %discard, label %color
discard:
  call void @air.discard_fragment()
  unreachable
color:
  ret <4 x float> <float 1.0, float 1.0, float 1.0, float 1.0>
}

!air.fragment = !{!0}
!0 = !{ptr @helper_discard, !1, !2}
!1 = !{!3}
!2 = !{}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
)";

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		for (const auto& [bit, name]: {
			std::pair { VK_SUBGROUP_FEATURE_CLUSTERED_BIT, "VK_SUBGROUP_FEATURE_CLUSTERED_BIT" },
			std::pair { VK_SUBGROUP_FEATURE_ARITHMETIC_BIT, "VK_SUBGROUP_FEATURE_ARITHMETIC_BIT" },
			std::pair { VK_SUBGROUP_FEATURE_SHUFFLE_BIT, "VK_SUBGROUP_FEATURE_SHUFFLE_BIT" },
			std::pair { VK_SUBGROUP_FEATURE_BALLOT_BIT, "VK_SUBGROUP_FEATURE_BALLOT_BIT" },
		}) {
			auto device = maskedDevice(gpu, Disabled { bit });
			auto library = device->newLibrary(quad_arith_metallib, quad_arith_metallib_len);
			if (!library) throw std::runtime_error("quad arithmetic library is missing");
			refused(name, [&] { device->newComputePipelineState(library->newFunction("q_int")); });
			auto fragment = device->newLibrary(quad_votes_metallib, quad_votes_metallib_len);
			if (bit == VK_SUBGROUP_FEATURE_BALLOT_BIT) {
				auto ballot = AirTest::authoredLibrary(device, quadBallot, Iridium::AIR::Function::Type::Fragment, { "quad_ballot" });
				refused(name, [&] { render(*device, ballot, "quad_ballot", fragment); });
			} else {
				refused(name, [&] { render(*device, fragment, "quadfrag", fragment); });
			}
		}

		Disabled mask;
		mask.stages = VK_SHADER_STAGE_FRAGMENT_BIT;
		auto device = maskedDevice(gpu, mask);
		auto quad = device->newLibrary(quad_votes_metallib, quad_votes_metallib_len);
		refused("subgroup supportedStages for fragment", [&] { render(*device, quad, "quadfrag", quad); });

		mask = {};
		mask.extendedTypes = true;
		device = maskedDevice(gpu, mask);
		auto narrow = device->newLibrary(quad_arith_metallib, quad_arith_metallib_len);
		refused("shaderSubgroupExtendedTypes", [&] { device->newComputePipelineState(narrow->newFunction("q_half")); });

		mask = {};
		mask.demote = true;
		device = maskedDevice(gpu, mask);
		quad = device->newLibrary(quad_votes_metallib, quad_votes_metallib_len);
		{
			AirTest::Device masked(device);
			checkHelperEdge(masked, quad);
		}
		std::puts("PASS helper queries without shaderDemoteToHelperInvocation in a shader without discard");
		auto discard = AirTest::authoredLibrary(device, helperWithDiscard, Iridium::AIR::Function::Type::Fragment, { "helper_discard" });
		refused("shaderDemoteToHelperInvocation", [&] { render(*device, discard, "helper_discard", quad); });

		mask = {};
		mask.sampleRateShading = true;
		device = maskedDevice(gpu, mask);
		auto interpolant = device->newLibrary(interpolant_metallib, interpolant_metallib_len);
		refused("sampleRateShading", [&] { render(*device, interpolant, "p_float4_perspective", interpolant); });
		for (const auto& masked: maskedDevices) masked->releaseCachedObjects();
		maskedDevices.clear();
	});
}
