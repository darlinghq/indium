// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <iridium/function-stitching.hpp>

#include <memory>

namespace Indium {
	class Device;
	class Function;
	class Library;

	using Iridium::StitchingArgument;
	using Iridium::StitchingGraph;
	using Iridium::StitchingInput;
	using Iridium::StitchingNode;
	using Iridium::StitchingResult;

	std::shared_ptr<Library> newStitchedLibrary(const std::shared_ptr<Device>& device,
		const std::vector<std::shared_ptr<Function>>& functions, const std::vector<StitchingGraph>& graphs,
		std::string* errorMessage = nullptr);
}
