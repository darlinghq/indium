// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <iridium/iridium.hpp>

namespace Iridium {
	// Indium supplies the region address at dispatch so the GPU can write the region.
	void* translateWithStageInRegionBuffer(const void* data, size_t size, size_t& outputSize,
		OutputInfo& outputInfo, std::string* errorMessage);
	void* translateEntryWithStageInRegionBuffer(const void* data, size_t size, const std::string& entry,
		size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage);
	void* translateLinkedWithStageInRegionBuffer(const void* data, size_t size, const std::string& entry,
		const std::vector<LinkedFunction>& linked, size_t& outputSize, OutputInfo& outputInfo, std::string* errorMessage);
};
