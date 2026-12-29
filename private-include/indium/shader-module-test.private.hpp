// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <indium/dynamic-vk.hpp>

namespace Indium {
	// Install after init(), and restore after all shader creation has finished.
	inline PFN_vkCreateShaderModule exchangeShaderModuleForTesting(PFN_vkCreateShaderModule replacement) {
		auto& create = DynamicVK::vkCreateShaderModule;
		if (!create.resolve()) {
			throw std::runtime_error("Cannot resolve vkCreateShaderModule");
		}
		auto original = reinterpret_cast<PFN_vkCreateShaderModule>(create.pointer);
		create.pointer = reinterpret_cast<void*>(replacement);
		return original;
	}
}
