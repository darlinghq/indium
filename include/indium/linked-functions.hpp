#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Indium {
	class Function;

	/**
	 * The functions a pipeline can call besides its own (MTLLinkedFunctions): visible functions of the library of
	 * the pipeline's function. `functions` and `binaryFunctions` are the ones a function table can name (a pipeline
	 * gives a FunctionHandle for them); `privateFunctions` can only be called directly.
	 */
	class LinkedFunctions {
	public:
		std::vector<std::shared_ptr<Function>> functions;
		std::vector<std::shared_ptr<Function>> binaryFunctions;
		std::vector<std::shared_ptr<Function>> privateFunctions;
		std::unordered_map<std::string, std::vector<std::shared_ptr<Function>>> groups;
	};
};
