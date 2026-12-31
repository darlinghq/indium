#pragma once

#include <llvm-c/BitReader.h>
#include <llvm-c/BitWriter.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/Linker.h>
#include <llvm-c/Transforms/PassBuilder.h>

#include <dlfcn.h>

#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace Iridium {
	namespace DynamicLLVM {
		bool init();
		void finit();

		/** Library filenames tried by init() in order for the given build-time LLVM version. */
		std::vector<std::string> candidateLibNames(const char* hostLibName, unsigned major, unsigned minor);

		/** "major.minor.patch" of the libLLVM that init() loaded, or "unloaded". */
		std::string loadedVersion();

		void* resolveSymbol(const char* name);

		struct DynamicFunctionBase {
			void* pointer;
			std::once_flag _resolveFlag;
			const char* name;

			DynamicFunctionBase(const char* _name):
				name(_name)
				{};

			bool resolve() {
				std::call_once(_resolveFlag, [&]() {
					pointer = resolveSymbol(name);
				});
				return !!pointer;
			};

			bool isAvailable() {
				return resolve();
			};

			operator bool() {
				return isAvailable();
			};
		};

		template<typename FuncPtr>
		struct DynamicFunction;

		template<typename Ret, typename... Arg>
		struct DynamicFunction<Ret(Arg...)>: public DynamicFunctionBase {
			DynamicFunction(const char* _name):
				DynamicFunctionBase(_name)
				{};

			Ret operator ()(Arg... arg) {
				if (!resolve()) {
					throw std::runtime_error(std::string("Failed to resolve ") + name);
				}
				Ret (*func)(Arg...) = reinterpret_cast<decltype(func)>(pointer);
				return func(std::forward<Arg>(arg)...);
			};
		};

		#define IRIDIUM_DYNAMICLLVM_FUNCTION_FOREACH(_macro) \
			_macro(LLVMBasicBlockAsValue) \
			_macro(LLVMConstIntGetSExtValue) \
			_macro(LLVMConstIntGetZExtValue) \
			_macro(LLVMConstRealGetDouble) \
			_macro(LLVMCountIncoming) \
			_macro(LLVMCountParamTypes) \
			_macro(LLVMCountStructElementTypes) \
			_macro(LLVMGetStructElementTypes) \
			_macro(LLVMStructTypeInContext) \
			_macro(LLVMCreatePassBuilderOptions) \
			_macro(LLVMCreateMemoryBufferWithMemoryRange) \
			_macro(LLVMDisposeMemoryBuffer) \
			_macro(LLVMDisposeMessage) \
			_macro(LLVMDisposeErrorMessage) \
			_macro(LLVMDisposeModule) \
			_macro(LLVMDisposePassBuilderOptions) \
			_macro(LLVMCreateBuilderInContext) \
			_macro(LLVMPositionBuilderBefore) \
			_macro(LLVMBuildRet) \
			_macro(LLVMBuildRetVoid) \
			_macro(LLVMDisposeBuilder) \
			_macro(LLVMInstructionClone) \
			_macro(LLVMInsertIntoBuilder) \
			_macro(LLVMSetOperand) \
			_macro(LLVMBuildSelect) \
			_macro(LLVMConstInt) \
			_macro(LLVMBuildPhi) \
			_macro(LLVMBuildCall2) \
			_macro(LLVMAddIncoming) \
			_macro(LLVMBuildGEP2) \
			_macro(LLVMBuildInsertElement) \
			_macro(LLVMBuildExtractElement) \
			_macro(LLVMBuildStore) \
			_macro(LLVMBuildAdd) \
			_macro(LLVMBuildMul) \
			_macro(LLVMBuildUDiv) \
			_macro(LLVMBuildURem) \
			_macro(LLVMBuildBr) \
			_macro(LLVMBuildCondBr) \
			_macro(LLVMAddGlobalInAddressSpace) \
			_macro(LLVMSetInitializer) \
			_macro(LLVMSetGlobalConstant) \
			_macro(LLVMConstArray) \
			_macro(LLVMGetAggregateElement) \
			_macro(LLVMIsGlobalConstant) \
			_macro(LLVMGetFirstGlobal) \
			_macro(LLVMGetNextGlobal) \
			_macro(LLVMBuildLShr) \
			_macro(LLVMBuildShl) \
			_macro(LLVMBuildAnd) \
			_macro(LLVMBuildOr) \
			_macro(LLVMBuildXor) \
			_macro(LLVMBuildTrunc) \
			_macro(LLVMBuildZExt) \
			_macro(LLVMBuildSExt) \
			_macro(LLVMBuildBitCast) \
			_macro(LLVMBuildIntCast2) \
			_macro(LLVMIntTypeInContext) \
			_macro(LLVMGetModuleDataLayout) \
			_macro(LLVMABISizeOfType) \
			_macro(LLVMOffsetOfElement) \
			_macro(LLVMGetVolatile) \
			_macro(LLVMBuildICmp) \
			_macro(LLVMInt32TypeInContext) \
			_macro(LLVMBuildLoad2) \
			_macro(LLVMSetAlignment) \
			_macro(LLVMGetAlignment) \
			_macro(LLVMGetArrayLength) \
			_macro(LLVMArrayType) \
			_macro(LLVMVectorType) \
			_macro(LLVMGetCalledValue) \
			_macro(LLVMGetCondition) \
			_macro(LLVMGetConstOpcode) \
			_macro(LLVMGetElementAsConstant) \
			_macro(LLVMGetElementType) \
			_macro(LLVMGetErrorMessage) \
			_macro(LLVMGetFCmpPredicate) \
			_macro(LLVMGetAllocatedType) \
			_macro(LLVMGetGEPSourceElementType) \
			_macro(LLVMGetICmpPredicate) \
			_macro(LLVMGetFirstBasicBlock) \
			_macro(LLVMGetFirstFunction) \
			_macro(LLVMGetNextFunction) \
			_macro(LLVMGetSection) \
			_macro(LLVMGetLinkage) \
			_macro(LLVMGetFirstInstruction) \
			_macro(LLVMGetFirstNamedMetadata) \
			_macro(LLVMGetFirstUse) \
			_macro(LLVMGetIncomingBlock) \
			_macro(LLVMGetIncomingValue) \
			_macro(LLVMGetIndices) \
			_macro(LLVMGetInitializer) \
			_macro(LLVMGetInstructionOpcode) \
			_macro(LLVMGetIntTypeWidth) \
			_macro(LLVMGetLastInstruction) \
			_macro(LLVMGetMaskValue) \
			_macro(LLVMGetMDNodeNumOperands) \
			_macro(LLVMGetMDNodeOperands) \
			_macro(LLVMGetMDString) \
			_macro(LLVMGetNamedFunction) \
			_macro(LLVMGetNamedMetadata) \
			_macro(LLVMGetNamedMetadataNumOperands) \
			_macro(LLVMGetNamedMetadataOperands) \
			_macro(LLVMGetNextBasicBlock) \
			_macro(LLVMGetNextInstruction) \
			_macro(LLVMGetNextUse) \
			_macro(LLVMGetNumContainedTypes) \
			_macro(LLVMGetNumIndices) \
			_macro(LLVMGetNumMaskElements) \
			_macro(LLVMGetNumOperands) \
			_macro(LLVMGetNumSuccessors) \
			_macro(LLVMGetOperand) \
			_macro(LLVMGetParam) \
			_macro(LLVMGetParamTypes) \
			_macro(LLVMGetPointerAddressSpace) \
			_macro(LLVMGetReturnType) \
			_macro(LLVMGetSuccessor) \
			_macro(LLVMGetTarget) \
			_macro(LLVMGetTypeByName) \
			_macro(LLVMGetTypeKind) \
			_macro(LLVMGetUndefMaskElem) \
			_macro(LLVMGetUser) \
			_macro(LLVMGetValueKind) \
			_macro(LLVMGetValueName2) \
			_macro(LLVMGetVectorSize) \
			_macro(LLVMGlobalGetValueType) \
			_macro(LLVMIsAConstantInt) \
			_macro(LLVMIsAMDString) \
			_macro(LLVMIsConstant) \
			_macro(LLVMIsNull) \
			_macro(LLVMIsConditional) \
			_macro(LLVMIsPackedStruct) \
			_macro(LLVMParseBitcode2) \
			_macro(LLVMParseBitcodeInContext2) \
			_macro(LLVMContextCreate) \
			_macro(LLVMModuleCreateWithNameInContext) \
			_macro(LLVMVoidTypeInContext) \
			_macro(LLVMGetDataLayoutStr) \
			_macro(LLVMSetDataLayout) \
			_macro(LLVMWriteBitcodeToMemoryBuffer) \
			_macro(LLVMGetBufferStart) \
			_macro(LLVMGetBufferSize) \
			_macro(LLVMContextDispose) \
			_macro(LLVMContextSetDiagnosticHandler) \
			_macro(LLVMGetDiagInfoDescription) \
			_macro(LLVMGetDiagInfoSeverity) \
			_macro(LLVMPrintModuleToString) \
			_macro(LLVMRunPasses) \
			_macro(LLVMSetTarget) \
			_macro(LLVMStructGetTypeAtIndex) \
			_macro(LLVMAddAttributeAtIndex) \
			_macro(LLVMCreateEnumAttribute) \
			_macro(LLVMGetCalledFunctionType) \
			_macro(LLVMGetCallSiteEnumAttribute) \
			_macro(LLVMGetEnumAttributeValue) \
			_macro(LLVMGetEnumAttributeKindForName) \
			_macro(LLVMGetModuleContext) \
			_macro(LLVMIsDeclaration) \
			_macro(LLVMIsFunctionVarArg) \
			_macro(LLVMRemoveCallSiteEnumAttribute) \
			_macro(LLVMRemoveEnumAttributeAtIndex) \
			_macro(LLVMGetUndef) \
			_macro(LLVMConstNull) \
			_macro(LLVMReplaceAllUsesWith) \
			_macro(LLVMInstructionEraseFromParent) \
			_macro(LLVMIsALoadInst) \
			_macro(LLVMIsAMDNode) \
			_macro(LLVMGetInstructionParent) \
			_macro(LLVMGetBasicBlockParent) \
			_macro(LLVMRemoveBasicBlockFromParent) \
			_macro(LLVMAppendExistingBasicBlock) \
			_macro(LLVMFunctionType) \
			_macro(LLVMAddFunction) \
			_macro(LLVMDeleteFunction) \
			_macro(LLVMSetValueName2) \
			_macro(LLVMTypeOf) \
			_macro(LLVMLinkModules2) \
			_macro(LLVMAppendBasicBlockInContext) \
			_macro(LLVMPositionBuilderAtEnd) \
			_macro(LLVMBuildSwitch) \
			_macro(LLVMAddCase) \
			_macro(LLVMBuildPtrToInt) \
			_macro(LLVMBuildIntToPtr) \
			_macro(LLVMBuildAlloca) \
			_macro(LLVMConstIntToPtr) \
			_macro(LLVMInt64TypeInContext) \
			_macro(LLVMFloatTypeInContext) \
			_macro(LLVMHalfTypeInContext) \
			_macro(LLVMSetLinkage) \
			_macro(LLVMCountParams) \
			_macro(LLVMGetNumArgOperands) \
			_macro(LLVMGetFunctionCallConv) \
			_macro(LLVMSetInstructionCallConv) \
			_macro(LLVMGetUsedValue)

		#define IRIDIUM_DYNAMICLLVM_FUNCTION_DECL(_name) \
			extern DynamicFunction<decltype(_name)> _name;

		IRIDIUM_DYNAMICLLVM_FUNCTION_FOREACH(IRIDIUM_DYNAMICLLVM_FUNCTION_DECL)
	};
};
