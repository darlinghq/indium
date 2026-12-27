// Copyright (C) 2026 Lubos Dolezel
//
// Checks removal of sample-rate interpolation and the safe failure path for modules that cannot be rewritten.

#include "sample-variable.h"
#include "sample-member.h"
#include "builtin-member.h"
#include "geometry-other.h"

#include <indium/indium.hpp>
#include <indium/dynamic-vk.hpp>
#include <indium/library.private.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

std::vector<uint32_t> words(const unsigned char* data, size_t length) {
	std::vector<uint32_t> result(length / sizeof(uint32_t));
	std::memcpy(result.data(), data, length);
	return result;
}

bool hasCapabilityOrSample(const std::vector<uint32_t>& module) {
	constexpr uint32_t opCapability = 17, opDecorate = 71, opMemberDecorate = 72;
	for (size_t at = 5; at < module.size();) {
		uint32_t count = module[at] >> 16;
		uint32_t opcode = module[at] & 0xffff;
		if (count == 0 || at + count > module.size()) return true;
		if ((opcode == opCapability && count == 2 && module[at + 1] == 35)
			|| (opcode == opDecorate && count >= 3 && module[at + 2] == 17)
			|| (opcode == opMemberDecorate && count >= 4 && module[at + 3] == 17)) return true;
		at += count;
	}
	return false;
}

bool save(const char* path, const std::vector<uint32_t>& module) {
	auto file = std::fopen(path, "wb");
	if (!file) return false;
	bool ok = std::fwrite(module.data(), sizeof(uint32_t), module.size(), file) == module.size();
	ok = std::fclose(file) == 0 && ok;
	return ok;
}

PFN_vkCreateShaderModule originalCreateShaderModule = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL rejectShaderModule(VkDevice, const VkShaderModuleCreateInfo*,
	const VkAllocationCallbacks*, VkShaderModule*) {
	return VK_ERROR_FEATURE_NOT_PRESENT;
}

}

int main(int argc, char** argv) {
	if (argc != 3) return 2;
	for (auto test: {
		std::tuple { sample_variable_spv, size_t(sample_variable_spv_len), argv[1], "a Sample variable", "sampled" },
		std::tuple { sample_member_spv, size_t(sample_member_spv_len), argv[2], "a Sample block member", "main" },
	}) {
		auto module = words(std::get<0>(test), std::get<1>(test));
		std::unordered_set<std::string> functions;
		bool found = Indium::spirvStageIOFeatureFunctions(module.data(), module.size(),
			Indium::StageIOFeature::SampleRateShading, functions);
		report(found && functions == std::unordered_set<std::string> { std::get<4>(test) },
			std::string(std::get<3>(test)) + " marks only its entry point");
		functions.clear();
		bool rewritten = Indium::spirvWithoutStageIOFeature(module, Indium::StageIOFeature::SampleRateShading, functions);
		report(rewritten && !hasCapabilityOrSample(module), std::string(std::get<3>(test)) + " loses SampleRateShading and Sample");
		report(save(std::get<2>(test), module), std::string(std::get<3>(test)) + " rewritten module is saved for spirv-val");
	}

	for (auto test: {
		std::tuple { builtin_member_spv, size_t(builtin_member_spv_len), "a built-in block member" },
		std::tuple { geometry_other_spv, size_t(geometry_other_spv_len), "a capability used for another reason" },
	}) {
		auto module = words(std::get<0>(test), std::get<1>(test));
		auto before = module;
		std::unordered_set<std::string> functions;
		report(!Indium::spirvWithoutStageIOFeature(module, Indium::StageIOFeature::PrimitiveId, functions)
			&& module == before && functions.empty(), std::string(std::get<2>(test)) + " is left intact");
	}

	Indium::init(nullptr, 0, false);
	if (Indium::copyAllDevices().empty()) {
		std::printf("SKIP no Vulkan device for module rejection check\n");
	} else {
		auto device = Indium::createSystemDefaultDevice();
		auto queue = device->newCommandQueue();
		if (!Indium::DynamicVK::vkCreateShaderModule.resolve()) return 3;
		originalCreateShaderModule = reinterpret_cast<PFN_vkCreateShaderModule>(Indium::DynamicVK::vkCreateShaderModule.pointer);
		Indium::DynamicVK::vkCreateShaderModule.pointer = reinterpret_cast<void*>(rejectShaderModule);
		Indium::LibraryReflection reflection;
		reflection.functions["main"].functionType = Indium::FunctionType::Fragment;
		std::string error;
		auto library = device->newLibrary(builtin_member_spv, builtin_member_spv_len, reflection, &error);
		Indium::DynamicVK::vkCreateShaderModule.pointer = reinterpret_cast<void*>(originalCreateShaderModule);
		report(!library && error.find("Vulkan rejected") != std::string::npos,
			"Vulkan rejection of a non-rewritable module fails library creation without a crash");
	}
	Indium::finit();
	return failures ? 1 : 0;
}
