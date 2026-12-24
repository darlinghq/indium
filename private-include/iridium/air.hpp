#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>

#include <llvm-c/Core.h>

#include <iridium/llvm.hpp>
#include <iridium/spirv.hpp>
#include <iridium/iridium.hpp>

namespace Iridium {
	namespace SPIRV {
		class Builder;
	};

	namespace AIR {
		class Library;

		class Function {
		public:
			enum class Type: uint8_t {
				Vertex = 0,
				Fragment = 1,
				Kernel = 2,
				Unqualified = 3,
				Visible = 4,
				Extern = 5,
				Intersection = 6,
			};

		private:
			// one context per function, so that translations on different threads share no LLVM state; it is
			// declared before the module so that the module is disposed of first
			LLVMSupport::Context _context { nullptr, DynamicLLVM::LLVMContextDispose };
			LLVMSupport::Module _module { nullptr, DynamicLLVM::LLVMDisposeModule };
			LLVMSupport::MemoryBuffer _bitcodeBuffer { nullptr, DynamicLLVM::LLVMDisposeMemoryBuffer };
			LLVMValueRef _function;
			// buffer parameters declared packed_<scalar>3, with a description for errors
			std::unordered_map<LLVMValueRef, std::string> _packed3Buffers;
			std::string _name;
			Type _type;
			size_t _positionOutputIndex = SIZE_MAX;
			size_t _vertexIDInputIndex = SIZE_MAX;
			std::vector<SPIRV::ResultID> _outputValueIDs;
			// for each output, the type its value is converted to before it is stored, or ResultIDInvalid to store it as is
			std::vector<SPIRV::ResultID> _outputStoreTypes;
			std::vector<SPIRV::ResultID> _parameterIDs;
			// the descriptions of the resources bound at program scope that the function uses, which became its
			// parameters after the declared ones (see bindProgramScopeResources)
			std::vector<LLVMValueRef> _programScopeBindings;

			void bindProgramScopeResources();

		public:
			Function(Type type, const std::string& name, const void* bitcode, size_t bitcodeSize);

			void analyze(SPIRV::Builder& builder, OutputInfo& outputInfo);
		};

		class Library {
			friend class Function;

		private:
			std::unordered_map<std::string, Function> _functions;
			OutputInfo _outputInfo;

		public:
			Library(const void* data, size_t size);

			const Function* getFunction(const std::string& name) const;

			void buildModule(SPIRV::Builder& builder, OutputInfo& outputInfo);
		};
	};
};
