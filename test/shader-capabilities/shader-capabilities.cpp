// Copyright (C) 2026 Darling Developers
//
// Table-driven host test for missingShaderCapabilities() and formatPipelineCreationFailure(), plus
// end-to-end OpCapability extraction via scanSpirv().
//
// Device feature table provenance:
//  - "hk" and "lvp": CAPTURED via vulkaninfo on Apple M1 (Honeykrisp-derived, Mesa 26.3.0-devel) and lavapipe.
//  - "tu a6xx", "tu a7xx", "radv", "anv", "v3dv": RECONSTRUCTED from Mesa source (tu_device.cc,
//    freedreno_devices.py, radv/anv/v3dv physical device feature setup), not captured from hardware.

#include <indium/shader-capabilities.private.hpp>
#include <indium/spirv-scan.private.hpp>

#include <cstdio>
#include <string>
#include <vector>

using namespace Indium;

namespace {

unsigned failures = 0;

void expect(bool ok, const std::string& what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
	failures += !ok;
}

struct DeviceCase {
	const char* name;
	ShaderCapabilityFeatures features;
	bool missing8Bit;
	bool missingInt64Atomics;
};

} // namespace

int main() {
	const DeviceCase devices[] = {
		// Captured from vulkaninfo
		{ "hk (captured)", { true, true, true, false, false, true, true, true, false }, false, true },
		{ "lvp (captured)", { true, true, true, true, true, true, true, true, true }, false, false },
		// Reconstructed from Mesa source
		{ "tu a6xx (reconstructed)", { false, false, false, false, false, true, true, true, false }, true, true },
		{ "tu a7xx (reconstructed)", { true, true, true, true, true, true, true, true, false }, false, false },
		{ "radv (reconstructed)", { true, true, true, true, true, true, true, true, true }, false, false },
		{ "anv (reconstructed)", { true, true, true, true, true, true, true, true, true }, false, false },
		{ "v3dv (reconstructed)", { true, true, true, false, false, true, true, false, false }, false, true },
	};

	const std::set<uint32_t> caps8Bit { SpirvCapability::StorageBuffer8BitAccess };
	const std::set<uint32_t> capsInt64Atomics { SpirvCapability::Int64, SpirvCapability::Int64Atomics };
	const std::set<uint32_t> capsPlain {};

	for (const auto& device: devices) {
		std::string prefix = std::string(device.name) + ": ";
		auto m8 = missingShaderCapabilities(caps8Bit, device.features);
		expect(m8.empty() == !device.missing8Bit, prefix + "StorageBuffer8BitAccess diagnosis");
		if (device.missing8Bit) {
			auto msg = formatPipelineCreationFailure("compute pipeline \"k\"", caps8Bit, device.features);
			expect(msg.find("StorageBuffer8BitAccess") != std::string::npos
				&& msg.find("storageBuffer8BitAccess") != std::string::npos,
				prefix + "message names StorageBuffer8BitAccess and Vulkan feature");
		}

		auto m64 = missingShaderCapabilities(capsInt64Atomics, device.features);
		bool hasAtomicsDiag = false;
		for (const auto& entry: m64) {
			if (entry.find("Int64Atomics") != std::string::npos) {
				hasAtomicsDiag = true;
			}
		}
		expect(hasAtomicsDiag == device.missingInt64Atomics, prefix + "Int64Atomics diagnosis");

		expect(missingShaderCapabilities(capsPlain, device.features).empty(), prefix + "plain shader has no missing capabilities");
		expect(formatPipelineCreationFailure("compute pipeline \"ok\"", capsPlain, device.features) == "Failed to create compute pipeline \"ok\"",
			prefix + "plain failure message has no capability suffix");
	}

	// All 8 tracked capabilities: each missing on an empty-feature device and clean on an all-true device
	{
		const ShaderCapabilityFeatures none {};
		const ShaderCapabilityFeatures all { true, true, true, true, true, true, true, true, true };
		const struct { uint32_t cap; const char* capName; const char* featureName; } allCaps[] = {
			{ SpirvCapability::StorageBuffer8BitAccess, "StorageBuffer8BitAccess", "storageBuffer8BitAccess" },
			{ SpirvCapability::UniformAndStorageBuffer8BitAccess, "UniformAndStorageBuffer8BitAccess", "uniformAndStorageBuffer8BitAccess" },
			{ SpirvCapability::StoragePushConstant8, "StoragePushConstant8", "storagePushConstant8" },
			{ SpirvCapability::Int64Atomics, "Int64Atomics", "shaderBufferInt64Atomics" },
			{ SpirvCapability::Int8, "Int8", "shaderInt8" },
			{ SpirvCapability::Int16, "Int16", "shaderInt16" },
			{ SpirvCapability::Int64, "Int64", "shaderInt64" },
			{ SpirvCapability::Float64, "Float64", "shaderFloat64" },
		};
		std::set<uint32_t> combined;
		for (const auto& item: allCaps) {
			combined.insert(item.cap);
			auto miss = missingShaderCapabilities({ item.cap }, none);
			expect(miss.size() == 1 && miss[0].find(item.capName) != std::string::npos && miss[0].find(item.featureName) != std::string::npos,
				std::string("missing ") + item.capName + " names capability and feature");
			expect(missingShaderCapabilities({ item.cap }, all).empty(),
				std::string("supported ") + item.capName + " reports no missing capability");
		}
		auto multiMsg = formatPipelineCreationFailure("compute pipeline \"all\"", combined, none);
		expect(missingShaderCapabilities(combined, none).size() == 8
			&& multiMsg.find(", ") != std::string::npos
			&& multiMsg.find("Float64") != std::string::npos
			&& multiMsg.find("StoragePushConstant8") != std::string::npos,
			"multiple missing capabilities join into one diagnostic message");
	}

	// Partial Int64Atomics support: not reported as unconditionally missing; phrased conditionally
	{
		ShaderCapabilityFeatures bufferOnly { true, true, true, true, false, true, true, true, false };
		expect(missingShaderCapabilities(capsInt64Atomics, bufferOnly).empty(),
			"buffer-only Int64Atomics is not unconditionally missing");
		auto msg = formatPipelineCreationFailure("compute pipeline \"a\"", capsInt64Atomics, bufferOnly);
		expect(msg.find("shaderSharedInt64Atomics") != std::string::npos
			&& msg.find("fails if shader uses shared 64-bit atomics") != std::string::npos
			&& msg.find("requires unsupported device capability") == std::string::npos,
			"buffer-only Int64Atomics emits conditional note without false unconditional claim");

		ShaderCapabilityFeatures sharedOnly { true, true, true, false, true, true, true, true, false };
		expect(missingShaderCapabilities(capsInt64Atomics, sharedOnly).empty(),
			"shared-only Int64Atomics is not unconditionally missing");
		auto msg2 = formatPipelineCreationFailure("compute pipeline \"b\"", capsInt64Atomics, sharedOnly);
		expect(msg2.find("shaderBufferInt64Atomics") != std::string::npos
			&& msg2.find("fails if shader uses buffer 64-bit atomics") != std::string::npos
			&& msg2.find("requires unsupported device capability") == std::string::npos,
			"shared-only Int64Atomics emits conditional note without false unconditional claim");
	}

	// End-to-end SPIR-V scan of OpCapability instructions into formatPipelineCreationFailure
	{
		constexpr uint32_t opCapability = (2u << 16) | 17u;
		std::vector<uint32_t> words {
			0x07230203u, 0x00010500u, 0u, 10u, 0u,
			opCapability, SpirvCapability::StorageBuffer8BitAccess,
			opCapability, SpirvCapability::Int64Atomics,
		};
		auto scanned = scanSpirv(words.data(), words.size() * sizeof(uint32_t));
		expect(scanned.has_value(), "synthetic SPIR-V module scans cleanly");
		if (scanned) {
			ShaderCapabilityFeatures a6xx { false, false, false, false, false, true, true, true, false };
			auto msg = formatPipelineCreationFailure("render vert frag", scanned->capabilities, a6xx);
			expect(msg.find("StorageBuffer8BitAccess") != std::string::npos
				&& msg.find("Int64Atomics") != std::string::npos,
				"scanned capabilities diagnose both StorageBuffer8BitAccess and Int64Atomics on a6xx");
		}
	}

	return failures ? 1 : 0;
}
