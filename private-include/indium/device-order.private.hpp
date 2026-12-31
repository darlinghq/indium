// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstddef>
#include <vector>

namespace Indium {
	/**
	 * How strongly a Vulkan device type is preferred as the default device: discrete GPUs first (on a
	 * Mac with several GPUs the default device is the discrete one), then integrated and virtual
	 * GPUs, then everything else.
	 */
	inline int deviceTypeRank(VkPhysicalDeviceType type) {
		switch (type) {
			case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return 3;
			case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 2;
			case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return 1;
			default:                                     return 0; // CPU, or a type we do not know
		}
	}

	/**
	 * The order in which the usable devices of the given types (in the loader's enumeration order) are
	 * offered, as indices into `types`. The first one is the default device.
	 *
	 * Devices are ranked first by standardFloatControls (see below), then by deviceTypeRank(), keeping
	 * the loader's order among devices that tie on both. A Mac has no software Metal device, so a CPU
	 * rasterizer (llvmpipe, lavapipe, SwiftShader) is only offered when there is no GPU at all.
	 *
	 * standardFloatControls[i], if present, says whether device i reports both
	 * shaderSignedZeroInfNanPreserveFloat32 and shaderSignedZeroInfNanPreserveFloat16
	 * (VkPhysicalDeviceFloatControlsProperties). mslc (the MSL-to-SPIR-V compiler every module indium is
	 * given to load goes through) always asks for the 32-bit mode, and additionally for the 16-bit mode
	 * whenever a module uses `half` (src/sema/module.cpp, `Emitter::emitEntryPoint`/`run`) -- this is how
	 * mslc models Metal's safe-math contract, which on Metal applies unconditionally, not only to some
	 * apps. A device missing either width cannot be given such a module at all
	 * (library.private.hpp, `unsupportedSignedZeroInfNanPreserve`); on real Mac hardware this can never
	 * be the *default* device, because every GPU Metal ever runs on supports its own safe-math semantics
	 * by construction. Picking it anyway as Darling's default, among several heterogeneous Vulkan
	 * devices where this can differ, is Darling's own device-selection gap, not a property of one host's
	 * GPU being "wrong" -- so this is ranked ahead of the discrete/integrated preference, not just used
	 * to break ties within it (confirmed by experiment, switching the default device by preference alone
	 * removed the failure: issue #3, SESSION-gt-shader-signedzeroinfnan.md §6.5, in the darling-zeugs
	 * repository). An absent entry (a vector shorter than types, including the default empty vector) is
	 * treated as supported, keeping the previous type-only order when no capability data is supplied --
	 * existing callers/tests that do not pass it are unaffected.
	 *
	 * This does not help a host whose only GPU lacks the capability (it still becomes the default, since
	 * there is no alternative); that case needs mslc itself not to depend on the capability for `half`,
	 * which is a separate, larger change, not made here.
	 */
	inline std::vector<size_t> orderDevices(const std::vector<VkPhysicalDeviceType>& types,
			const std::vector<bool>& standardFloatControls = {}) {
		const bool haveGPU = std::any_of(types.begin(), types.end(), [](VkPhysicalDeviceType type) {
			return deviceTypeRank(type) > 0;
		});

		const auto supportsStandardFloatControls = [&](size_t i) {
			return i >= standardFloatControls.size() || standardFloatControls[i];
		};

		std::vector<size_t> order;
		for (size_t i = 0; i < types.size(); ++i) {
			if (haveGPU && types[i] == VK_PHYSICAL_DEVICE_TYPE_CPU) {
				continue;
			}
			order.push_back(i);
		}

		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
			const bool capableA = supportsStandardFloatControls(a);
			const bool capableB = supportsStandardFloatControls(b);
			if (capableA != capableB) {
				return capableA > capableB;
			}
			return deviceTypeRank(types[a]) > deviceTypeRank(types[b]);
		});

		return order;
	}
};
