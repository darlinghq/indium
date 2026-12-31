// Copyright (C) 2026 Lubos Dolezel

#pragma once

#include <iridium/iridium.hpp>

#include <variant>

namespace Iridium {
	struct StitchingInput { size_t argumentIndex; };
	struct StitchingResult { size_t nodeIndex; };
	using StitchingArgument = std::variant<StitchingInput, StitchingResult>;

	struct StitchingNode {
		std::string name;
		std::vector<StitchingArgument> arguments;
		std::vector<size_t> controlDependencies;
	};

	struct StitchingGraph {
		std::string name;
		std::vector<StitchingNode> nodes;
		std::optional<size_t> output;
		bool alwaysInline = false;
	};

	using StitchedAIR = std::unordered_map<std::string, std::vector<uint8_t>>;

	StitchedAIR stitchAIR(const std::vector<LinkedFunction>& functions,
		const std::vector<StitchingGraph>& graphs);
}
