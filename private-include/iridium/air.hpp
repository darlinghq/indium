#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <memory>
#include <set>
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

		/**
		 * A function of a library that is not an entry point (a [[visible]] function, among others): its bitcode,
		 * which is linked into the module of an entry function that calls it, directly or through a function table.
		 */
		struct LinkableFunction {
			uint8_t type = 0;
			const void* bitcode = nullptr;
			size_t bitcodeSize = 0;
		};
		using LinkableFunctions = std::unordered_map<std::string, LinkableFunction>;

		/** The visible functions an entry function's calls can reach. */
		struct LinkContext {
			LinkableFunctions linkable;
			// Functions declared by this library and supplied by a dynamic library at pipeline creation.
			std::set<std::string> imports;
			// the functions a call through an address can call, or nullptr for every visible function in `linkable`
			const std::set<std::string>* candidates = nullptr;
		};

		enum class StageInRegionBinding {
			SpecializationConstants,
			BufferAddress,
		};

		class Function {
			friend class Library;

		public:
			enum class Type: uint8_t {
				Vertex = 0,
				Fragment = 1,
				Kernel = 2,
				Unqualified = 3,
				Visible = 4,
				Extern = 5,
				Intersection = 6,
				Mesh = 7,
				Object = 8,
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
			// the threadgroup memory arguments, which became globals (see lowerThreadgroupArguments)
			struct ThreadgroupArgument {
				size_t parameter;
				size_t index;
				LLVMValueRef global;
				LLVMTypeRef elementType;
				size_t elementSize;
			};
			std::vector<ThreadgroupArgument> _threadgroupArguments;
			// An explicit imageblock becomes one dispatch-sized workgroup array.
			struct Imageblock {
				LLVMValueRef global = nullptr;
				size_t elementSize = 0;
			};
			Imageblock _imageblock;
			bool _implicitImageblock = false;
			LLVMValueRef _implicitImageblockDescription = nullptr;
			// see FunctionInfo::externalFunctions and callsThroughAddresses
			std::vector<std::string> _externalFunctions;
			bool _callsThroughAddresses = false;

			bool usesRasterOrderGroups() const;
			void bindProgramScopeResources();
			void lowerImageblock();
			void lowerThreadgroupArguments();

		public:
			/**
			 * @param link The visible functions that calls of this function may reach. They must outlive the
			 * constructor only.
			 */
			Function(Type type, const std::string& name, const void* bitcode, size_t bitcodeSize, const LinkContext* link = nullptr);

			void analyze(SPIRV::Builder& builder, OutputInfo& outputInfo,
				StageInRegionBinding regionBinding = StageInRegionBinding::SpecializationConstants);
		};

		class Library {
			friend class Function;

		private:
			std::unordered_map<std::string, Function> _functions;
			LinkContext _link;
			std::set<std::string> _candidates;
			OutputInfo _outputInfo;

		public:
			Library(const void* data, size_t size, const std::string* entry = nullptr);

			/**
			 * The library with only its entry function `entry`, which calls the visible functions `linked` (of this
			 * library or others): see Iridium::translateLinked.
			 */
			Library(const void* data, size_t size, const std::string& entry, const std::vector<LinkedFunction>& linked);

			const Function* getFunction(const std::string& name) const;

			void buildModule(SPIRV::Builder& builder, OutputInfo& outputInfo,
				StageInRegionBinding regionBinding = StageInRegionBinding::SpecializationConstants);
		};
	};
};
