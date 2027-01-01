#include <optional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <iridium/air.hpp>
#include <iridium/function-stitching.private.hpp>
#include <iridium/bits.hpp>
#include <iridium/spirv.hpp>
#include <iridium/translation-budget.hpp>
#include <iridium/pixel-formats.hpp>
#include <iridium/dynamic-llvm.hpp>
#include <iridium/tile-image-access.hpp>

#include <llvm-c/BitReader.h>
#include <llvm/Config/llvm-config.h>
#include <algorithm>
#include <functional>
#include <iterator>
#include <cmath>
#include <numeric>

namespace DynamicLLVM = Iridium::DynamicLLVM;

// The last error LLVM reported on this thread.
static thread_local std::string llvmDiagnostic;

// Without a handler of our own LLVM prints an error, such as one about broken bitcode, and ends the process.
static void keepLLVMDiagnostic(LLVMDiagnosticInfoRef info, void*) {
	if (DynamicLLVM::LLVMGetDiagInfoSeverity(info) != LLVMDSError) {
		return;
	}
	if (auto description = DynamicLLVM::LLVMGetDiagInfoDescription(info)) {
		llvmDiagnostic = description;
		DynamicLLVM::LLVMDisposeMessage(description);
	}
}

static void meterModule(LLVMModuleRef module) {
	for (auto function = DynamicLLVM::LLVMGetFirstFunction(module); function;
		function = DynamicLLVM::LLVMGetNextFunction(function)) {
		Iridium::TranslationBudget::currentStep("AIR function table");
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block;
			block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			Iridium::TranslationBudget::currentStep("AIR control flow");
			for (auto instruction = DynamicLLVM::LLVMGetFirstInstruction(block); instruction;
				instruction = DynamicLLVM::LLVMGetNextInstruction(instruction)) {
				Iridium::TranslationBudget::currentInstruction("AIR instructions", sizeof(void*));
			}
		}
	}
}

// Whether `function` is a function the module declares as an undefined weak symbol (extern_weak), such as one that AIR
// places in its air.externally_defined section for a runtime to provide.
static bool isUndefinedWeakFunction(LLVMValueRef function) {
	using namespace Iridium;
	return function && DynamicLLVM::LLVMGetValueKind(function) == LLVMFunctionValueKind && DynamicLLVM::LLVMIsDeclaration(function)
		&& DynamicLLVM::LLVMGetLinkage(function) == LLVMExternalWeakLinkage;
}

// The name AIR gives a type in an intrinsic's name: i32, f16, v4f32 and so on. Empty for a type it has no such name for.
static std::string airTypeToken(LLVMTypeRef type) {
	using namespace Iridium;
	switch (DynamicLLVM::LLVMGetTypeKind(type)) {
		case LLVMIntegerTypeKind:
			return "i" + std::to_string(DynamicLLVM::LLVMGetIntTypeWidth(type));
		case LLVMHalfTypeKind:
			return "f16";
		case LLVMFloatTypeKind:
			return "f32";
		case LLVMDoubleTypeKind:
			return "f64";
		case LLVMVectorTypeKind: {
			auto element = airTypeToken(DynamicLLVM::LLVMGetElementType(type));
			return element.empty() || element[0] == 'v' ? std::string() : "v" + std::to_string(DynamicLLVM::LLVMGetVectorSize(type)) + element;
		}
		default:
			return {};
	}
}

// QUIRK: a module may call `mtl.force_not_checked.load.<type>.p<N>`, declared extern_weak in its
// air.externally_defined section, without testing that it is defined (the iOS Simulator runtime's own Metal
// libraries do). No library defines it, and its meaning is not documented. Each call is translated as a plain load
// of <type> (the function's return type) from its one argument, a pointer in address space N: the behaviour the
// name says ("load", "not checked"). Evidence: inference from the symbol name only (tier 5), approved by the
// maintainer on 2026-12-24; no OS version is known. Only a declaration whose name, return type and parameter all
// agree is treated so; any other undefined function stays refused. Its tests against null become "defined".
// Test: test/force-not-checked-load (force-not-checked-load and force-not-checked-load-refused).
static void lowerForceNotCheckedLoads(LLVMModuleRef module) {
	using namespace Iridium;
	static const std::string prefix = "mtl.force_not_checked.load.";
	auto context = DynamicLLVM::LLVMGetModuleContext(module);
	std::vector<LLVMValueRef> functions;
	for (auto function = DynamicLLVM::LLVMGetFirstFunction(module); function; function = DynamicLLVM::LLVMGetNextFunction(function)) {
		size_t length = 0;
		const char* name = DynamicLLVM::LLVMGetValueName2(function, &length);
		if (DynamicLLVM::LLVMIsDeclaration(function) && std::string(name, length).compare(0, prefix.size(), prefix) == 0) {
			functions.push_back(function);
		}
	}
	for (auto function: functions) {
		size_t length = 0;
		const char* rawName = DynamicLLVM::LLVMGetValueName2(function, &length);
		const std::string rest = std::string(rawName, length).substr(prefix.size());
		auto type = DynamicLLVM::LLVMGlobalGetValueType(function);
		if (DynamicLLVM::LLVMIsFunctionVarArg(type) || DynamicLLVM::LLVMCountParamTypes(type) != 1) {
			continue;
		}
		LLVMTypeRef parameter;
		DynamicLLVM::LLVMGetParamTypes(type, &parameter);
		auto result = DynamicLLVM::LLVMGetReturnType(type);
		if (DynamicLLVM::LLVMGetTypeKind(parameter) != LLVMPointerTypeKind) {
			continue;
		}
		auto token = airTypeToken(result);
		if (token.empty() || rest != token + ".p" + std::to_string(DynamicLLVM::LLVMGetPointerAddressSpace(parameter))) {
			continue;
		}

		std::vector<LLVMValueRef> calls;
		std::vector<LLVMValueRef> comparisons;
		for (auto use = DynamicLLVM::LLVMGetFirstUse(function); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
				continue;
			}
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(user);
			if (opcode == LLVMCall && DynamicLLVM::LLVMGetCalledValue(user) == function && DynamicLLVM::LLVMGetCalledFunctionType(user) == type) {
				if (std::find(calls.begin(), calls.end(), user) == calls.end()) {
					calls.push_back(user);
				}
			} else if (opcode == LLVMICmp) {
				auto other = DynamicLLVM::LLVMGetOperand(user, DynamicLLVM::LLVMGetOperand(user, 0) == function ? 1 : 0);
				auto predicate = DynamicLLVM::LLVMGetICmpPredicate(user);
				if (DynamicLLVM::LLVMIsConstant(other) && DynamicLLVM::LLVMIsNull(other) && (predicate == LLVMIntEQ || predicate == LLVMIntNE)
					&& DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(user)) == LLVMIntegerTypeKind
					&& std::find(comparisons.begin(), comparisons.end(), user) == comparisons.end()) {
					comparisons.push_back(user);
				}
			}
		}
		// the natural alignment of the type, as MSL lays it out (a 3-component vector as a 4-component one)
		auto scalarType = DynamicLLVM::LLVMGetTypeKind(result) == LLVMVectorTypeKind ? DynamicLLVM::LLVMGetElementType(result) : result;
		unsigned scalarBytes = DynamicLLVM::LLVMGetTypeKind(scalarType) == LLVMIntegerTypeKind ? (DynamicLLVM::LLVMGetIntTypeWidth(scalarType) + 7) / 8
			: DynamicLLVM::LLVMGetTypeKind(scalarType) == LLVMHalfTypeKind ? 2 : DynamicLLVM::LLVMGetTypeKind(scalarType) == LLVMFloatTypeKind ? 4 : 8;
		unsigned components = DynamicLLVM::LLVMGetTypeKind(result) == LLVMVectorTypeKind ? DynamicLLVM::LLVMGetVectorSize(result) : 1;
		unsigned alignment = scalarBytes * (components == 3 ? 4 : components);
		if (alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > 16) {
			continue;
		}

		auto builder = DynamicLLVM::LLVMCreateBuilderInContext(context);
		for (auto call: calls) {
			DynamicLLVM::LLVMPositionBuilderBefore(builder, call);
			auto load = DynamicLLVM::LLVMBuildLoad2(builder, result, DynamicLLVM::LLVMGetOperand(call, 0), "");
			DynamicLLVM::LLVMSetAlignment(load, alignment);
			DynamicLLVM::LLVMReplaceAllUsesWith(call, load);
			DynamicLLVM::LLVMInstructionEraseFromParent(call);
		}
		DynamicLLVM::LLVMDisposeBuilder(builder);
		// the function is there: its address is not null
		for (auto comparison: comparisons) {
			bool equal = DynamicLLVM::LLVMGetICmpPredicate(comparison) == LLVMIntEQ;
			DynamicLLVM::LLVMReplaceAllUsesWith(comparison, DynamicLLVM::LLVMConstInt(DynamicLLVM::LLVMTypeOf(comparison), equal ? 0 : 1, false));
			DynamicLLVM::LLVMInstructionEraseFromParent(comparison);
		}
		if (!DynamicLLVM::LLVMGetFirstUse(function)) {
			DynamicLLVM::LLVMDeleteFunction(function);
		}
	}
}

// No library defines the module's undefined weak functions, so their addresses are null, as an undefined weak symbol's
// is. Code that calls such a function tests its address first: each comparison of the address with null is replaced
// with its result here, so that the passes that simplify the control flow drop the calls it guards. A call that is not
// guarded stays, and is refused when it is translated.
static void resolveUndefinedWeakFunctions(LLVMModuleRef module) {
	using namespace Iridium;
	for (auto function = DynamicLLVM::LLVMGetFirstFunction(module); function; function = DynamicLLVM::LLVMGetNextFunction(function)) {
		if (!isUndefinedWeakFunction(function)) {
			continue;
		}
		std::vector<LLVMValueRef> comparisons;
		for (auto use = DynamicLLVM::LLVMGetFirstUse(function); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(user) != LLVMICmp) {
				continue;
			}
			auto other = DynamicLLVM::LLVMGetOperand(user, DynamicLLVM::LLVMGetOperand(user, 0) == function ? 1 : 0);
			auto predicate = DynamicLLVM::LLVMGetICmpPredicate(user);
			if (DynamicLLVM::LLVMIsConstant(other) && DynamicLLVM::LLVMIsNull(other) && (predicate == LLVMIntEQ || predicate == LLVMIntNE)
				&& std::find(comparisons.begin(), comparisons.end(), user) == comparisons.end()) {
				comparisons.push_back(user);
			}
		}
		for (auto comparison: comparisons) {
			bool equal = DynamicLLVM::LLVMGetICmpPredicate(comparison) == LLVMIntEQ;
			auto boolType = DynamicLLVM::LLVMTypeOf(comparison);
			if (DynamicLLVM::LLVMGetTypeKind(boolType) != LLVMIntegerTypeKind) {
				// a comparison of vectors of addresses
				continue;
			}
			DynamicLLVM::LLVMReplaceAllUsesWith(comparison, DynamicLLVM::LLVMConstInt(boolType, equal ? 1 : 0, false));
			DynamicLLVM::LLVMInstructionEraseFromParent(comparison);
		}
	}
}


// special thanks to https://github.com/YuAo/MetalLibraryArchive for information on the library format

// we use LLVM's C API because it's much more stable than the C++ API and it's good enough for our needs

// Calls to helper functions are resolved by inlining the callee into the kernel before translation, so that
// every pointer keeps the type the kernel's argument description gives it and the translator only ever sees
// one function. Calls through function addresses are turned into direct calls first (see FunctionPointerResolver).
// Recursion, and a call that has no body to inline, are refused here. The module comes from outside,
// so the walk is bounded in depth and in the size of the expanded function.
uint64_t Iridium::visibleFunctionAddress(const std::string& name) {
	// 64-bit FNV-1a of the name. A library cannot have two functions of one name, and the translation refuses
	// a library in which two visible functions get one value.
	uint64_t hash = 0xcbf29ce484222325ull;
	for (unsigned char c: name) {
		hash ^= c;
		hash *= 0x100000001b3ull;
	}
	return hash ? hash : 1;
};

namespace {

constexpr unsigned maxCallDepth = 128;
constexpr uint64_t maxInlinedInstructions = 1u << 20;

struct CallGraphWalk {
	LLVMContextRef context;
	// functions on the current path (true) and finished ones (false)
	std::unordered_map<LLVMValueRef, bool> onPath;
	// the instruction count of a finished function with everything it calls expanded
	std::unordered_map<LLVMValueRef, uint64_t> expandedSize;
	std::vector<std::pair<LLVMValueRef, LLVMValueRef>> inlinedCalls; // call, callee

	static std::string nameOf(LLVMValueRef function) {
		size_t length = 0;
		auto name = DynamicLLVM::LLVMGetValueName2(function, &length);
		return name ? std::string(name, length) : std::string();
	}

	uint64_t visit(LLVMValueRef function, unsigned depth) {
		Iridium::TranslationBudget::Nesting budgetNesting("AIR call graph");
		if (depth > maxCallDepth) {
			throw std::runtime_error("Calls are nested too deeply (function " + nameOf(function) + ")");
		}
		onPath[function] = true;
		uint64_t size = 0;
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
				++size;
				auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(inst);
				if (opcode == LLVMInvoke || opcode == LLVMCallBr) {
					throw std::runtime_error("Unsupported call instruction in function " + nameOf(function));
				}
				if (opcode != LLVMCall) {
					continue;
				}
				auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
				if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind) {
					// what the called address is, which tells a function table (an address loaded from memory) from
					// other forms
					std::string through = "an address";
					if (callee && DynamicLLVM::LLVMGetValueKind(callee) == LLVMArgumentValueKind) {
						through = "an address passed as an argument";
					} else if (callee && DynamicLLVM::LLVMGetValueKind(callee) == LLVMInstructionValueKind) {
						auto calleeOpcode = DynamicLLVM::LLVMGetInstructionOpcode(callee);
						through = calleeOpcode == LLVMLoad ? "an address loaded from memory"
							: calleeOpcode == LLVMSelect || calleeOpcode == LLVMPHI ? "a choice between addresses"
							: "a computed address";
					}
					throw std::runtime_error("Indirect calls are not supported (through " + through + ", in function " + nameOf(function) + ")");
				}
				auto calleeName = nameOf(callee);
				if (DynamicLLVM::LLVMIsDeclaration(callee)) {
					// intrinsics are translated one by one later, and an undefined weak function is null (see
					// resolveUndefinedWeakFunctions); anything else has nothing to inline
					if (calleeName.compare(0, 4, "air.") != 0 && calleeName.compare(0, 5, "llvm.") != 0
						&& calleeName != "_Z2CP.MTL_CONTROL_POINT_FN" && !isUndefinedWeakFunction(callee)) {
						throw std::runtime_error("Call to function " + calleeName + ", which has no body");
					}
					continue;
				}
				auto calleeType = DynamicLLVM::LLVMGlobalGetValueType(callee);
				if (DynamicLLVM::LLVMGetCalledFunctionType(inst) != calleeType || DynamicLLVM::LLVMIsFunctionVarArg(calleeType)) {
					throw std::runtime_error("Call to function " + calleeName + " does not match its definition");
				}
				auto state = onPath.find(callee);
				if (state != onPath.end() && state->second) {
					throw std::runtime_error("Recursive call of function " + calleeName);
				}
				uint64_t calleeSize;
				if (state == onPath.end()) {
					calleeSize = visit(callee, depth + 1);
				} else {
					calleeSize = expandedSize.at(callee);
				}
				size += calleeSize;
				if (size > maxInlinedInstructions) {
					throw std::runtime_error("The function is too large once its calls are inlined");
				}
				inlinedCalls.emplace_back(inst, callee);
			}
		}
		onPath[function] = false;
		expandedSize[function] = size;
		return size;
	}
};

// Whether a type is or contains a pointer. Outside device and constant memory a pointer names a texture, a sampler or
// a buffer argument, none of which has a SPIR-V composite form.
static bool typeHoldsPointer(LLVMTypeRef type) {
	switch (Iridium::DynamicLLVM::LLVMGetTypeKind(type)) {
		case LLVMPointerTypeKind:
			return true;
		case LLVMStructTypeKind: {
			auto count = Iridium::DynamicLLVM::LLVMCountStructElementTypes(type);
			for (unsigned i = 0; i < count; ++i) {
				if (typeHoldsPointer(Iridium::DynamicLLVM::LLVMStructGetTypeAtIndex(type, i))) {
					return true;
				}
			}
			return false;
		}
		case LLVMArrayTypeKind:
			return typeHoldsPointer(Iridium::DynamicLLVM::LLVMGetElementType(type));
		default:
			return false;
	}
}

static std::vector<uint32_t> aggregateIndices(LLVMValueRef inst) {
	auto indices = Iridium::DynamicLLVM::LLVMGetIndices(inst);
	return std::vector<uint32_t>(indices, indices + Iridium::DynamicLLVM::LLVMGetNumIndices(inst));
}

// The value an extractvalue at `path` of `aggregate` reads, following the insertvalue and extractvalue instructions
// the aggregate was put together with, down to a constant or undefined aggregate. nullptr when it can't be followed to one value (the aggregate is loaded,
// merged in a phi, or only part of the member was inserted).
static LLVMValueRef aggregateMember(LLVMValueRef aggregate, std::vector<uint32_t> path, LLVMTypeRef memberType) {
	using namespace Iridium;
	for (;;) {
		auto kind = DynamicLLVM::LLVMGetValueKind(aggregate);
		if (kind == LLVMUndefValueValueKind || kind == LLVMPoisonValueValueKind) {
			return DynamicLLVM::LLVMGetUndef(memberType);
		}
		if (kind == LLVMConstantAggregateZeroValueKind) {
			return DynamicLLVM::LLVMConstNull(memberType);
		}
		// what the inserts started from, when a constant value was inserted first (insertvalue of constants is folded)
		if (kind == LLVMConstantStructValueKind || kind == LLVMConstantArrayValueKind) {
			aggregate = DynamicLLVM::LLVMGetOperand(aggregate, path.front());
			path.erase(path.begin());
			if (path.empty()) {
				return aggregate;
			}
			continue;
		}
		if (kind != LLVMInstructionValueKind) {
			return nullptr;
		}
		auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(aggregate);
		if (opcode == LLVMExtractValue) {
			auto indices = aggregateIndices(aggregate);
			indices.insert(indices.end(), path.begin(), path.end());
			path = std::move(indices);
			aggregate = DynamicLLVM::LLVMGetOperand(aggregate, 0);
		} else if (opcode == LLVMInsertValue) {
			auto indices = aggregateIndices(aggregate);
			auto common = std::min(indices.size(), path.size());
			if (!std::equal(indices.begin(), indices.begin() + common, path.begin())) {
				// another member
				aggregate = DynamicLLVM::LLVMGetOperand(aggregate, 0);
			} else if (indices.size() <= path.size()) {
				// the inserted value or a member of it
				path.erase(path.begin(), path.begin() + indices.size());
				aggregate = DynamicLLVM::LLVMGetOperand(aggregate, 1);
				if (path.empty()) {
					return aggregate;
				}
			} else {
				return nullptr;
			}
		} else {
			return nullptr;
		}
	}
}

// A texture or sampler is a pointer in AIR, and a structure of them that is copied as integers leaves pairs of ptrtoint
// and inttoptr behind. A texture has no number in SPIR-V, but it needs none for that: the pointer that comes out is the
// one that went in. Any other use of the number is left, and is refused by the translation.
// gives back the pointer where it was turned into a number and into the same pointer type again; Example (#bybylang): fn fold(f) { for n = ptrtoint(p) in f { for u = inttoptr(n) where u.type == p.type { u.uses = p; erase(u) }; if n unused { erase(n) } } }
static void foldPointerIntegers(LLVMValueRef function) {
	using namespace Iridium;
	std::vector<LLVMValueRef> integers;
	for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) == LLVMPtrToInt
				&& DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(inst)) == LLVMIntegerTypeKind
				&& DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(inst)) == 64) {
				integers.push_back(inst);
			}
		}
	}
	for (auto integer: integers) {
		auto pointer = DynamicLLVM::LLVMGetOperand(integer, 0);
		std::vector<LLVMValueRef> users;
		for (auto use = DynamicLLVM::LLVMGetFirstUse(integer); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			users.push_back(DynamicLLVM::LLVMGetUser(use));
		}
		for (auto user: users) {
			if (DynamicLLVM::LLVMGetValueKind(user) == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(user) == LLVMIntToPtr
				&& DynamicLLVM::LLVMTypeOf(user) == DynamicLLVM::LLVMTypeOf(pointer)) {
				DynamicLLVM::LLVMReplaceAllUsesWith(user, pointer);
				DynamicLLVM::LLVMInstructionEraseFromParent(user);
			}
		}
		if (!DynamicLLVM::LLVMGetFirstUse(integer)) {
			DynamicLLVM::LLVMInstructionEraseFromParent(integer);
		}
	}
}

// Aggregates that hold a texture, sampler or buffer pointer, such as a structure pairing a texture with its sampler that
// a helper builds and the caller takes apart, can't be translated as values. Where each member that is read can be
// traced to the value inserted there, the read is replaced by that value, and instructions left without users are
// removed.
static void forwardAggregateMembers(LLVMValueRef function) {
	using namespace Iridium;
	std::vector<LLVMValueRef> aggregateInstructions;
	for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(inst);
			if (opcode != LLVMExtractValue && opcode != LLVMInsertValue) {
				continue;
			}
			if (!typeHoldsPointer(DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0)))) {
				continue;
			}
			aggregateInstructions.push_back(inst);
			if (opcode == LLVMExtractValue) {
				auto member = aggregateMember(DynamicLLVM::LLVMGetOperand(inst, 0), aggregateIndices(inst), DynamicLLVM::LLVMTypeOf(inst));
				if (member && member != inst) {
					DynamicLLVM::LLVMReplaceAllUsesWith(inst, member);
				}
			}
		}
	}
	// users come after their operands, so removing in reverse order frees each chain in one pass
	for (auto it = aggregateInstructions.rbegin(); it != aggregateInstructions.rend(); ++it) {
		if (!DynamicLLVM::LLVMGetFirstUse(*it)) {
			DynamicLLVM::LLVMInstructionEraseFromParent(*it);
		}
	}
}

// Whether `call` calls an AIR texture or sampler intrinsic that only reads: sampling, gathers, reads, size queries
// and is_null_texture. Translating such a call twice does nothing but compute its value twice.
static bool isReadOnlyTextureCall(LLVMValueRef call) {
	using namespace Iridium;
	if (DynamicLLVM::LLVMGetValueKind(call) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(call) != LLVMCall) {
		return false;
	}
	auto callee = DynamicLLVM::LLVMGetCalledValue(call);
	if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind || !DynamicLLVM::LLVMIsDeclaration(callee)) {
		return false;
	}
	if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(call)) == LLVMVoidTypeKind) {
		return false;
	}
	size_t length = 0;
	auto rawName = DynamicLLVM::LLVMGetValueName2(callee, &length);
	std::string_view name(rawName ? rawName : "", rawName ? length : 0);
	for (std::string_view prefix: { "air.sample_", "air.gather_", "air.read_texture_", "air.read_depth_", "air.get_width_",
		"air.get_height_", "air.get_depth_", "air.get_array_size_", "air.get_num_samples_", "air.get_num_mip_levels_",
		"air.is_null_", "air.calculate_" }) {
		if (name.substr(0, prefix.size()) == prefix) {
			return true;
		}
	}
	return false;
}

// Whether an intrinsic reads the texture `texture` by coordinates.
// whether some use of the texture is a read_texture call; Example (#bybylang): fn is_read_by_coordinates(t) { any(u.name starts "air.read_texture_" for u in reads_of(t)) }
static bool isReadByCoordinates(LLVMValueRef texture) {
	using namespace Iridium;
	for (auto use = DynamicLLVM::LLVMGetFirstUse(texture); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
		auto user = DynamicLLVM::LLVMGetUser(use);
		if (!isReadOnlyTextureCall(user) || DynamicLLVM::LLVMGetOperand(user, 0) != texture) {
			continue;
		}
		size_t length = 0;
		auto rawName = DynamicLLVM::LLVMGetValueName2(DynamicLLVM::LLVMGetCalledValue(user), &length);
		if (std::string_view(rawName ? rawName : "", rawName ? length : 0).substr(0, 17) == "air.read_texture_") {
			return true;
		}
	}
	return false;
}

// The object a pointer into a local variable or a global (such as a program-scope constant array) points into,
// looking through getelementptr and pointer casts; nullptr for any other pointer (device or constant memory, a
// texture or sampler argument, or one that is chosen by a select or phi).
static LLVMValueRef logicalRoot(LLVMValueRef pointer) {
	using namespace Iridium;
	for (;;) {
		auto kind = DynamicLLVM::LLVMGetValueKind(pointer);
		if (kind == LLVMGlobalVariableValueKind) {
			return pointer;
		}
		unsigned opcode;
		if (kind == LLVMInstructionValueKind) {
			opcode = DynamicLLVM::LLVMGetInstructionOpcode(pointer);
			if (opcode == LLVMAlloca) {
				return pointer;
			}
		} else if (kind == LLVMConstantExprValueKind) {
			opcode = DynamicLLVM::LLVMGetConstOpcode(pointer);
		} else {
			return nullptr;
		}
		if (opcode != LLVMGetElementPtr && opcode != LLVMBitCast && opcode != LLVMAddrSpaceCast) {
			return nullptr;
		}
		pointer = DynamicLLVM::LLVMGetOperand(pointer, 0);
	}
}

static bool isAlloca(LLVMValueRef value) {
	using namespace Iridium;
	return value && DynamicLLVM::LLVMGetValueKind(value) == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(value) == LLVMAlloca;
}

// The callee of an air.get_null_texture_* call (see foldNullTextures), or nullptr.
static LLVMValueRef nullTextureCallee(LLVMValueRef value) {
	using namespace Iridium;
	if (DynamicLLVM::LLVMGetValueKind(value) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(value) != LLVMCall) {
		return nullptr;
	}
	auto callee = DynamicLLVM::LLVMGetCalledValue(value);
	if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind || DynamicLLVM::LLVMGetNumOperands(value) != 1) {
		return nullptr;
	}
	size_t length = 0;
	auto rawName = DynamicLLVM::LLVMGetValueName2(callee, &length);
	std::string_view name(rawName ? rawName : "", rawName ? length : 0);
	return name.substr(0, 21) == "air.get_null_texture_" || name.substr(0, 19) == "air.get_null_depth_" ? callee : nullptr;
}

// The handles a texture or sampler pointer may be: an argument, a null texture (named by the callee that makes one), or
// either of the two a select picks between. False for anything else.
static bool collectHandles(LLVMValueRef value, std::vector<LLVMValueRef>& objects, unsigned depth = 0) {
	using namespace Iridium;
	LLVMValueRef object = nullptr;
	if (DynamicLLVM::LLVMGetValueKind(value) == LLVMArgumentValueKind) {
		object = value;
	} else if (auto callee = nullTextureCallee(value)) {
		object = callee;
	} else if (depth < 16 && DynamicLLVM::LLVMGetValueKind(value) == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(value) == LLVMSelect) {
		return collectHandles(DynamicLLVM::LLVMGetOperand(value, 1), objects, depth + 1) && collectHandles(DynamicLLVM::LLVMGetOperand(value, 2), objects, depth + 1);
	} else {
		return false;
	}
	if (std::find(objects.begin(), objects.end(), object) == objects.end()) {
		objects.push_back(object);
	}
	return true;
}

// The position in `objects` of the handle `value` is (see collectHandles), made with `builder`.
static LLVMValueRef handleChoice(LLVMBuilderRef builder, LLVMTypeRef int32Type, LLVMValueRef value, const std::vector<LLVMValueRef>& objects) {
	using namespace Iridium;
	if (DynamicLLVM::LLVMGetValueKind(value) == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(value) == LLVMSelect) {
		auto ifTrue = handleChoice(builder, int32Type, DynamicLLVM::LLVMGetOperand(value, 1), objects);
		auto ifFalse = handleChoice(builder, int32Type, DynamicLLVM::LLVMGetOperand(value, 2), objects);
		return DynamicLLVM::LLVMBuildSelect(builder, DynamicLLVM::LLVMGetOperand(value, 0), ifTrue, ifFalse, "");
	}
	auto callee = nullTextureCallee(value);
	auto object = callee ? callee : value;
	return DynamicLLVM::LLVMConstInt(int32Type, std::find(objects.begin(), objects.end(), object) - objects.begin(), 0);
}

// A phi of pointers that SPIR-V cannot choose between (see selectAtUses) becomes a phi of which one is chosen, and a
// select of them where the phi was, which selectAtUses then moves into the uses. That needs every pointer that can
// come in to be available there: a texture or sampler argument, or a local variable or global constant itself or a
// getelementptr of one, all with the same source element type and number of indices, whose indices then get phis of
// their own. An incoming pointer may also be another such phi (the structurizer chains them), the phi itself (around a
// loop) or undefined. Phis with anything else coming in are left alone, as are the phis that one of them comes into.
static void choosePointerPhis(LLVMModuleRef module, LLVMValueRef function) {
	using namespace Iridium;
	auto context = DynamicLLVM::LLVMGetModuleContext(module);
	struct Shape {
		bool usable = true;
		bool handles = false;
		bool logical = false;
		// how a local or constant object comes in: not yet seen (0), as a pointer to the whole object (1), or through
		// a getelementptr (2) of sourceType with indices of indexTypes
		int form = 0;
		LLVMTypeRef sourceType = nullptr;
		std::vector<LLVMTypeRef> indexTypes;
		// an index that is the same constant in every getelementptr (a struct member, the leading 0) stays that constant;
		// nullptr for the others, which get phis
		std::vector<LLVMValueRef> fixedIndices;
		std::vector<LLVMValueRef> objects;
		LLVMValueRef choice = nullptr;
		std::vector<LLVMValueRef> indexPhis;
	};
	std::vector<LLVMValueRef> phis;
	std::unordered_map<LLVMValueRef, Shape> shapes;
	for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst && DynamicLLVM::LLVMGetInstructionOpcode(inst) == LLVMPHI; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(inst)) == LLVMPointerTypeKind) {
				phis.push_back(inst);
				shapes[inst];
			}
		}
	}
	auto isStep = [](LLVMValueRef value) {
		auto kind = DynamicLLVM::LLVMGetValueKind(value);
		return (kind == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(value) == LLVMGetElementPtr) ||
			(kind == LLVMConstantExprValueKind && DynamicLLVM::LLVMGetConstOpcode(value) == LLVMGetElementPtr);
	};
	auto isUndefined = [](LLVMValueRef value) {
		auto kind = DynamicLLVM::LLVMGetValueKind(value);
		return kind == LLVMUndefValueValueKind || kind == LLVMPoisonValueValueKind;
	};
	// merges what comes into each phi until nothing changes; a phi that another one comes into has its shape
	auto merge = [](Shape& into, const Shape& from) {
		if (!from.usable) {
			into.usable = false;
			return;
		}
		into.handles = into.handles || from.handles;
		into.logical = into.logical || from.logical;
		if (from.form) {
			if (into.form && (into.form != from.form || into.sourceType != from.sourceType || into.indexTypes != from.indexTypes)) {
				into.usable = false;
			}
			if (into.form && into.usable) {
				for (size_t j = 0; j < into.fixedIndices.size(); ++j) {
					if (into.fixedIndices[j] != from.fixedIndices[j]) {
						into.fixedIndices[j] = nullptr;
					}
				}
			} else {
				into.fixedIndices = from.fixedIndices;
			}
			into.form = from.form;
			into.sourceType = from.sourceType;
			into.indexTypes = from.indexTypes;
		}
		for (auto object: from.objects) {
			if (std::find(into.objects.begin(), into.objects.end(), object) == into.objects.end()) {
				into.objects.push_back(object);
			}
		}
		if (into.handles && into.logical) {
			into.usable = false;
		}
	};
	for (bool changed = true; changed;) {
		changed = false;
		for (auto phi: phis) {
			auto& shape = shapes[phi];
			if (!shape.usable) {
				continue;
			}
			Shape next = shape;
			for (unsigned k = 0, count = DynamicLLVM::LLVMCountIncoming(phi); k < count && next.usable; ++k) {
				auto value = DynamicLLVM::LLVMGetIncomingValue(phi, k);
				if (value == phi || isUndefined(value)) {
					continue;
				}
				auto other = shapes.find(value);
				if (other != shapes.end()) {
					merge(next, other->second);
					continue;
				}
				Shape incoming;
				if (collectHandles(value, incoming.objects)) {
					incoming.handles = true;
				} else if (auto root = logicalRoot(value)) {
					incoming.logical = true;
					incoming.objects.push_back(root);
					incoming.form = value == root ? 1 : 2;
					if (value != root) {
						if (!isStep(value) || DynamicLLVM::LLVMGetOperand(value, 0) != root) {
							incoming.usable = false;
						} else {
							incoming.sourceType = DynamicLLVM::LLVMGetGEPSourceElementType(value);
							for (int i = 1; i < DynamicLLVM::LLVMGetNumOperands(value); ++i) {
								auto index = DynamicLLVM::LLVMGetOperand(value, i);
								incoming.indexTypes.push_back(DynamicLLVM::LLVMTypeOf(index));
								incoming.fixedIndices.push_back(DynamicLLVM::LLVMIsAConstantInt(index) ? index : nullptr);
							}
						}
					}
				} else {
					incoming.usable = false;
				}
				merge(next, incoming);
			}
			if (next.usable != shape.usable || next.objects.size() != shape.objects.size() || next.handles != shape.handles || next.logical != shape.logical
				|| next.form != shape.form || next.fixedIndices != shape.fixedIndices) {
				shape = next;
				changed = true;
			}
		}
		// a phi that comes into one that cannot be chosen cannot be either, and the other way round
		for (auto phi: phis) {
			for (unsigned k = 0, count = DynamicLLVM::LLVMCountIncoming(phi); k < count; ++k) {
				auto other = shapes.find(DynamicLLVM::LLVMGetIncomingValue(phi, k));
				if (other != shapes.end() && other->first != phi && other->second.usable != shapes[phi].usable) {
					other->second.usable = false;
					shapes[phi].usable = false;
					changed = true;
				}
			}
		}
	}

	std::vector<LLVMValueRef> chosenPhis;
	for (auto phi: phis) {
		auto& shape = shapes[phi];
		if (shape.usable && !shape.objects.empty() && (shape.handles || shape.logical)) {
			chosenPhis.push_back(phi);
		}
	}
	if (chosenPhis.empty()) {
		return;
	}
	auto builder = DynamicLLVM::LLVMCreateBuilderInContext(context);
	auto int32Type = DynamicLLVM::LLVMInt32TypeInContext(context);
	// the choice is the position of the object in the list of the phi's objects, which connected phis share
	for (auto phi: chosenPhis) {
		auto& shape = shapes[phi];
		DynamicLLVM::LLVMPositionBuilderBefore(builder, phi);
		shape.choice = DynamicLLVM::LLVMBuildPhi(builder, int32Type, "");
		for (size_t j = 0; j < shape.indexTypes.size(); ++j) {
			shape.indexPhis.push_back(shape.fixedIndices[j] ? shape.fixedIndices[j] : DynamicLLVM::LLVMBuildPhi(builder, shape.indexTypes[j], ""));
		}
	}
	for (auto phi: chosenPhis) {
		auto& shape = shapes[phi];
		for (unsigned k = 0, count = DynamicLLVM::LLVMCountIncoming(phi); k < count; ++k) {
			auto value = DynamicLLVM::LLVMGetIncomingValue(phi, k);
			auto block = DynamicLLVM::LLVMGetIncomingBlock(phi, k);
			LLVMValueRef choice;
			std::vector<LLVMValueRef> indices;
			auto other = shapes.find(value);
			if (other != shapes.end()) {
				// another phi (or this one): its choice counts in its own objects, which are all among this phi's (they
				// were merged into them), so it is renumbered where the two lists differ
				auto& from = other->second;
				choice = from.choice;
				if (from.objects != shape.objects) {
					DynamicLLVM::LLVMPositionBuilderBefore(builder, DynamicLLVM::LLVMGetLastInstruction(block));
					LLVMValueRef renumbered = DynamicLLVM::LLVMConstInt(int32Type, 0, 0);
					for (size_t r = 0; r < from.objects.size(); ++r) {
						auto target = std::find(shape.objects.begin(), shape.objects.end(), from.objects[r]) - shape.objects.begin();
						auto isThis = DynamicLLVM::LLVMBuildICmp(builder, LLVMIntEQ, from.choice, DynamicLLVM::LLVMConstInt(int32Type, r, 0), "");
						renumbered = DynamicLLVM::LLVMBuildSelect(builder, isThis, DynamicLLVM::LLVMConstInt(int32Type, target, 0), renumbered, "");
					}
					choice = renumbered;
				}
				indices = from.indexPhis;
			} else if (isUndefined(value)) {
				choice = DynamicLLVM::LLVMGetUndef(int32Type);
				for (auto type: shape.indexTypes) {
					indices.push_back(DynamicLLVM::LLVMGetUndef(type));
				}
			} else if (shape.handles) {
				DynamicLLVM::LLVMPositionBuilderBefore(builder, DynamicLLVM::LLVMGetLastInstruction(block));
				choice = handleChoice(builder, int32Type, value, shape.objects);
			} else {
				auto object = logicalRoot(value);
				choice = DynamicLLVM::LLVMConstInt(int32Type, std::find(shape.objects.begin(), shape.objects.end(), object) - shape.objects.begin(), 0);
				for (size_t j = 0; j < shape.indexTypes.size(); ++j) {
					indices.push_back(DynamicLLVM::LLVMGetOperand(value, j + 1));
				}
			}
			DynamicLLVM::LLVMAddIncoming(shape.choice, &choice, &block, 1);
			for (size_t j = 0; j < shape.indexPhis.size(); ++j) {
				// indexPhis holds the fixed index itself where there is no phi
				if (!shape.fixedIndices[j]) {
					DynamicLLVM::LLVMAddIncoming(shape.indexPhis[j], &indices[j], &block, 1);
				}
			}
		}
	}
	for (auto phi: chosenPhis) {
		auto& shape = shapes[phi];
		auto insertion = phi;
		while (DynamicLLVM::LLVMGetInstructionOpcode(insertion) == LLVMPHI) {
			insertion = DynamicLLVM::LLVMGetNextInstruction(insertion);
		}
		DynamicLLVM::LLVMPositionBuilderBefore(builder, insertion);
		LLVMValueRef chosen = nullptr;
		for (size_t r = 0; r < shape.objects.size(); ++r) {
			auto pointer = shape.objects[r];
			if (DynamicLLVM::LLVMGetValueKind(pointer) == LLVMFunctionValueKind) {
				// a null texture, made again where it is chosen
				pointer = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(pointer), pointer, nullptr, 0, "");
			}
			if (shape.form == 2) {
				pointer = DynamicLLVM::LLVMBuildGEP2(builder, shape.sourceType, pointer, shape.indexPhis.data(), static_cast<unsigned>(shape.indexPhis.size()), "");
			}
			if (!chosen) {
				chosen = pointer;
			} else {
				auto isThis = DynamicLLVM::LLVMBuildICmp(builder, LLVMIntEQ, shape.choice, DynamicLLVM::LLVMConstInt(int32Type, r, 0), "");
				chosen = DynamicLLVM::LLVMBuildSelect(builder, isThis, pointer, chosen, "");
			}
		}
		DynamicLLVM::LLVMReplaceAllUsesWith(phi, chosen);
	}
	for (auto phi: chosenPhis) {
		DynamicLLVM::LLVMInstructionEraseFromParent(phi);
	}
	DynamicLLVM::LLVMDisposeBuilder(builder);
}

// SPIR-V cannot choose between some pointers at all. A texture or sampler is a handle, not an address, and Vulkan
// allows neither a select of pointers to them nor one of the images themselves; a local variable or global constant
// has no address either, and a pointer to one can only be selected with variable pointers. Metal code picks between
// textures (`cond ? a : b`) and between local arrays or constant tables as freely as between buffers, which compiles to
// a select of the pointers, or to a phi that the passes turn into one. Such a select is moved into its uses instead:
//   - a texture or sampler intrinsic that only reads is made once with each handle, and the results are selected;
//   - a getelementptr is made from each pointer, and the two results selected (and then moved further in turn);
//   - a load reads through each pointer, and the values are selected;
//   - a store through a select of two local variables, which only the thread can see, stores into each one either the
//     value or what it already holds.
// Selects of selects are taken apart one level at a time. A select of device or constant addresses is left alone,
// since those are values (see the select translation), and so is a select that has any other use, such as a texture
// write. Both pointers are accessed, so an access through the one that is not chosen must be valid: reads through it
// are discarded, and a store through it writes back what was there.
static void selectAtUses(LLVMModuleRef module, LLVMValueRef function) {
	using namespace Iridium;
	LLVMBuilderRef builder = nullptr;
	for (bool changed = true; changed;) {
		changed = false;
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst;) {
				auto select = inst;
				inst = DynamicLLVM::LLVMGetNextInstruction(inst);
				if (DynamicLLVM::LLVMGetInstructionOpcode(select) != LLVMSelect
					|| DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(select)) != LLVMPointerTypeKind) {
					continue;
				}
				if (!DynamicLLVM::LLVMGetFirstUse(select)) {
					// one that a phi made into a choice (see choosePointerPhis) came into; it would be translated, and
					// it may be a select that has no translation
					DynamicLLVM::LLVMInstructionEraseFromParent(select);
					changed = true;
					continue;
				}
				auto rootTrue = logicalRoot(DynamicLLVM::LLVMGetOperand(select, 1));
				auto rootFalse = logicalRoot(DynamicLLVM::LLVMGetOperand(select, 2));
				bool logical = rootTrue || rootFalse;
				std::vector<LLVMValueRef> users;
				bool movable = true;
				for (auto use = DynamicLLVM::LLVMGetFirstUse(select); use && movable; use = DynamicLLVM::LLVMGetNextUse(use)) {
					auto user = DynamicLLVM::LLVMGetUser(use);
					if (isReadOnlyTextureCall(user)) {
						// fine for handles; a logical pointer is never an operand of one
					} else if (!logical || DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
						movable = false;
					} else {
						auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(user);
						if (opcode == LLVMGetElementPtr || opcode == LLVMLoad) {
							// the select is the pointer operand, not an index
							movable = DynamicLLVM::LLVMGetOperand(user, 0) == select;
						} else if (opcode == LLVMStore) {
							movable = DynamicLLVM::LLVMGetOperand(user, 0) != select && isAlloca(rootTrue) && isAlloca(rootFalse);
						} else {
							movable = false;
						}
					}
					if (movable && std::find(users.begin(), users.end(), user) == users.end()) {
						users.push_back(user);
					}
				}
				if (!movable) {
					continue;
				}
				if (!builder) {
					builder = DynamicLLVM::LLVMCreateBuilderInContext(DynamicLLVM::LLVMGetModuleContext(module));
				}
				auto condition = DynamicLLVM::LLVMGetOperand(select, 0);
				for (auto user: users) {
					LLVMValueRef pointers[2] = { DynamicLLVM::LLVMGetOperand(select, 1), DynamicLLVM::LLVMGetOperand(select, 2) };
					LLVMValueRef choices[2];
					bool store = DynamicLLVM::LLVMGetInstructionOpcode(user) == LLVMStore;
					for (unsigned side = 0; side < 2; ++side) {
						DynamicLLVM::LLVMPositionBuilderBefore(builder, user);
						choices[side] = DynamicLLVM::LLVMInstructionClone(user);
						if (store) {
							// store into this side the value if it is chosen, else what it holds
							auto value = DynamicLLVM::LLVMGetOperand(user, 0);
							auto held = DynamicLLVM::LLVMBuildLoad2(builder, DynamicLLVM::LLVMTypeOf(value), pointers[side], "");
							DynamicLLVM::LLVMSetAlignment(held, DynamicLLVM::LLVMGetAlignment(user));
							auto kept = side == 0
								? DynamicLLVM::LLVMBuildSelect(builder, condition, value, held, "")
								: DynamicLLVM::LLVMBuildSelect(builder, condition, held, value, "");
							DynamicLLVM::LLVMSetOperand(choices[side], 0, kept);
							DynamicLLVM::LLVMSetOperand(choices[side], 1, pointers[side]);
						} else {
							// the callee of a call is its last operand, which is never the select
							for (int i = 0; i < DynamicLLVM::LLVMGetNumOperands(user); ++i) {
								if (DynamicLLVM::LLVMGetOperand(user, i) == select) {
									DynamicLLVM::LLVMSetOperand(choices[side], i, pointers[side]);
								}
							}
						}
						DynamicLLVM::LLVMInsertIntoBuilder(builder, choices[side]);
					}
					if (!store) {
						DynamicLLVM::LLVMPositionBuilderBefore(builder, user);
						auto chosen = DynamicLLVM::LLVMBuildSelect(builder, condition, choices[0], choices[1], "");
						DynamicLLVM::LLVMReplaceAllUsesWith(user, chosen);
					}
					if (inst == user) {
						inst = DynamicLLVM::LLVMGetNextInstruction(user);
					}
					DynamicLLVM::LLVMInstructionEraseFromParent(user);
				}
				DynamicLLVM::LLVMInstructionEraseFromParent(select);
				changed = true;
			}
		}
	}
	if (builder) {
		DynamicLLVM::LLVMDisposeBuilder(builder);
	}
}

// Whether `value` is an undefined (or poison) pointer.
// an undef or poison value of a pointer type; Example (#bybylang): fn is_undefined_pointer(v) { v.kind in [Undef, Poison] and v.type is Pointer }
static bool isUndefinedPointer(LLVMValueRef value) {
	using namespace Iridium;
	auto kind = DynamicLLVM::LLVMGetValueKind(value);
	return (kind == LLVMUndefValueValueKind || kind == LLVMPoisonValueValueKind)
		&& DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(value)) == LLVMPointerTypeKind;
}

// A pointer variable that is used without having been given an address is an undefined value after the normalization, for
// which there is no address to pass to the GPU. An address computed from it is undefined too, what is loaded through it
// may be any value, for which zero is taken, and a store through it may go anywhere, so it is dropped.
// removes loads, stores and address steps through undefined pointers until none is left; Example (#bybylang): fn fold_undefined(f) { repeat { for i in f where i.address is undefined { i.uses = zero_or_undef(i.type); erase(i) } } until unchanged }
static void foldUndefinedAddresses(LLVMValueRef function) {
	using namespace Iridium;
	for (bool changed = true; changed;) {
		changed = false;
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst;) {
				auto next = DynamicLLVM::LLVMGetNextInstruction(inst);
				auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(inst);
				bool store = opcode == LLVMStore;
				if ((store || opcode == LLVMLoad || opcode == LLVMGetElementPtr)
					&& isUndefinedPointer(DynamicLLVM::LLVMGetOperand(inst, store ? 1 : 0))) {
					if (!store) {
						auto type = DynamicLLVM::LLVMTypeOf(inst);
						DynamicLLVM::LLVMReplaceAllUsesWith(inst, DynamicLLVM::LLVMGetTypeKind(type) == LLVMPointerTypeKind
							? DynamicLLVM::LLVMGetUndef(type) : DynamicLLVM::LLVMConstNull(type));
					}
					DynamicLLVM::LLVMInstructionEraseFromParent(inst);
					changed = true;
				}
				inst = next;
			}
		}
	}
}

// A default-constructed texture (`texture2d<float>()` in Metal) is a null texture, which the module gets from an
// air.get_null_texture_* call; nothing is bound to it, so it has no translation of its own. What a use of it gives is
// known at translation time, as for a texture argument nothing is bound to (see is_null_texture in the texture
// intrinsics): is_null_texture is true, a size, level or sample count is zero, and a sample, gather or read gives zero.
// A write to it is dropped, as Vulkan drops a write through a null descriptor. Its uses are replaced by those values
// here, after a select between it and a bound texture has been moved into the uses (see selectAtUses); any other use is
// left, and is refused by the translation.
//
// A texture variable that is used without having been given a texture (on the path of a function constant that leaves
// its argument out, say) is an undefined value after the normalization. What a use of it gives is undefined as well, so
// it may be taken for the null texture.
static void foldNullTextures(LLVMValueRef function) {
	using namespace Iridium;
	std::vector<LLVMValueRef> nullTextures;
	std::vector<LLVMValueRef> undefinedTextureCalls;
	// a write does nothing, a query of an undefined texture gives zero (is_null gives true); Example (#bybylang): fn fold(call) { if not call.is_write { call.uses = call.is_null ? true : zero(call.type) }; erase(call) }
	auto foldCall = [](LLVMValueRef call) {
		auto callee = DynamicLLVM::LLVMGetCalledValue(call);
		size_t length = 0;
		auto rawName = callee ? DynamicLLVM::LLVMGetValueName2(callee, &length) : nullptr;
		std::string_view name(rawName ? rawName : "", rawName ? length : 0);
		if (name.substr(0, 18) == "air.write_texture_") {
			DynamicLLVM::LLVMInstructionEraseFromParent(call);
			return;
		}
		if (!isReadOnlyTextureCall(call)) {
			return;
		}
		auto type = DynamicLLVM::LLVMTypeOf(call);
		auto value = name.substr(0, 12) == "air.is_null_"
			? DynamicLLVM::LLVMConstInt(type, 1, 0)
			: DynamicLLVM::LLVMConstNull(type);
		DynamicLLVM::LLVMReplaceAllUsesWith(call, value);
		DynamicLLVM::LLVMInstructionEraseFromParent(call);
	};
	for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
				continue;
			}
			auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
			if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind) {
				continue;
			}
			size_t length = 0;
			auto rawName = DynamicLLVM::LLVMGetValueName2(callee, &length);
			std::string_view name(rawName ? rawName : "", rawName ? length : 0);
			if (name.substr(0, 21) == "air.get_null_texture_" || name.substr(0, 19) == "air.get_null_depth_") {
				nullTextures.push_back(inst);
			} else if (name.substr(0, 4) == "air." && DynamicLLVM::LLVMGetNumOperands(inst) >= 2
				&& isUndefinedPointer(DynamicLLVM::LLVMGetOperand(inst, 0))) {
				undefinedTextureCalls.push_back(inst);
			}
		}
	}
	for (auto call: undefinedTextureCalls) {
		foldCall(call);
	}
	for (auto nullTexture: nullTextures) {
		std::vector<LLVMValueRef> users;
		for (auto use = DynamicLLVM::LLVMGetFirstUse(nullTexture); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (std::find(users.begin(), users.end(), user) == users.end()) {
				users.push_back(user);
			}
		}
		for (auto user: users) {
			// the texture is the first operand of every texture intrinsic
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(user) != LLVMCall
				|| DynamicLLVM::LLVMGetNumOperands(user) < 2 || DynamicLLVM::LLVMGetOperand(user, 0) != nullTexture) {
				continue;
			}
			foldCall(user);
		}
		if (!DynamicLLVM::LLVMGetFirstUse(nullTexture)) {
			DynamicLLVM::LLVMInstructionEraseFromParent(nullTexture);
		}
	}
}

// Calls of visible functions. A [[visible]] function is not part of the module of the entry function that calls it:
// it is a function of its own, with its own module, in the entry function's library or in another library that a
// pipeline links (MTLLinkedFunctions). The visible functions an entry function can reach are linked into its module,
// after which a direct call of one is an ordinary call that is inlined. A direct call of a visible function that the
// module does not define calls a declaration named after the function with the suffix ".MTL_VISIBLE_FN_REF".
//
// A call through an address (an entry loaded from a function table, a function pointer) cannot be inlined as it is,
// since SPIR-V has no calls through addresses: it becomes a call of a dispatcher that compares the address with the
// function table value (Iridium::visibleFunctionAddress) of each candidate visible function that has the call's type
// and calls the one it is, which the walk then inlines like any call. A use of a visible function's address as a
// value is replaced by that same number, so an address taken in the shader and one the application put in a table
// compare alike.
//
// An address that is none of the candidates is a table entry the application did not set to a function the pipeline
// links, which Metal leaves undefined: the call does nothing and gives an undefined value. So does a direct call of
// a visible function that is not linked, which a pipeline does not allow (FunctionInfo::externalFunctions).
class FunctionPointerResolver {
	static constexpr std::string_view referenceSuffix = ".MTL_VISIBLE_FN_REF";

	LLVMModuleRef _module;
	LLVMContextRef _context;
	const Iridium::AIR::LinkContext& _link;
	std::string _entry;
	// the visible functions linked into the module, with their function table values
	std::vector<std::pair<LLVMValueRef, uint64_t>> _visible;
	std::unordered_map<LLVMTypeRef, LLVMValueRef> _dispatchers;
	std::set<std::string> _linked;

	static std::string nameOf(LLVMValueRef value) {
		return CallGraphWalk::nameOf(value);
	}

	static bool isIndirectCall(LLVMValueRef inst) {
		if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
			return false;
		}
		// a function address is a pointer in address space 0; a call through any other pointer (or inline assembly)
		// stays as it is, and is refused by the translation
		auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
		if (!callee || DynamicLLVM::LLVMGetValueKind(callee) == LLVMFunctionValueKind || DynamicLLVM::LLVMGetValueKind(callee) == LLVMInlineAsmValueKind) {
			return false;
		}
		auto type = DynamicLLVM::LLVMTypeOf(callee);
		return DynamicLLVM::LLVMGetTypeKind(type) == LLVMPointerTypeKind && DynamicLLVM::LLVMGetPointerAddressSpace(type) == 0;
	}

	// the visible function a declaration of the module stands for, or an empty string
	std::string referencedName(LLVMValueRef function) const {
		auto name = nameOf(function);
		if (name.size() > referenceSuffix.size() && name.compare(name.size() - referenceSuffix.size(), referenceSuffix.size(), referenceSuffix) == 0) {
			return name.substr(0, name.size() - referenceSuffix.size());
		}
		return (_link.linkable.count(name) || _link.imports.count(name)) ? name : std::string();
	}

	// The functions the entry function can reach: what it calls, the visible functions linked into the module, and
	// what the functions it reaches call or take the address of. A module may have more functions than one entry
	// function needs.
	std::set<LLVMValueRef> reachable() {
		std::set<LLVMValueRef> result;
		std::vector<LLVMValueRef> pending;
		// the visible functions linked for calls through addresses are reached through the dispatchers made later
		std::vector<std::string> roots(_linked.begin(), _linked.end());
		roots.push_back(_entry);
		for (auto& root: roots) {
			auto function = DynamicLLVM::LLVMGetNamedFunction(_module, root.c_str());
			if (function && result.insert(function).second) {
				pending.push_back(function);
			}
		}
		while (!pending.empty()) {
			auto function = pending.back();
			pending.pop_back();
			for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
				for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
					auto count = DynamicLLVM::LLVMGetNumOperands(inst);
					for (int i = 0; i < count; ++i) {
						auto operand = DynamicLLVM::LLVMGetOperand(inst, i);
						if (operand && DynamicLLVM::LLVMGetValueKind(operand) == LLVMFunctionValueKind && result.insert(operand).second) {
							pending.push_back(operand);
						}
					}
				}
			}
		}
		return result;
	}

	bool callsThroughAddresses() {
		for (auto function: reachable()) {
			for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
				for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
					if (isIndirectCall(inst)) {
						return true;
					}
				}
			}
		}
		return false;
	}

	bool isCandidate(const std::string& name) const {
		auto found = _link.linkable.find(name);
		if (found == _link.linkable.end() || found->second.type != static_cast<uint8_t>(Iridium::AIR::Function::Type::Visible)) {
			return false;
		}
		return !_link.candidates || _link.candidates->count(name);
	}

	void linkOne(const std::string& name) {
		if (!_linked.insert(name).second) {
			return;
		}
		auto existing = DynamicLLVM::LLVMGetNamedFunction(_module, name.c_str());
		if (existing && !DynamicLLVM::LLVMIsDeclaration(existing)) {
			// the module has its own copy of the function
			return;
		}
		auto& linkable = _link.linkable.at(name);
		auto buffer = DynamicLLVM::LLVMCreateMemoryBufferWithMemoryRange(static_cast<const char*>(linkable.bitcode), linkable.bitcodeSize, "", false);
		if (!buffer) {
			throw std::runtime_error("Failed to read the bitcode of function " + name);
		}
		LLVMModuleRef other = nullptr;
		bool failed = DynamicLLVM::LLVMParseBitcodeInContext2(_context, buffer, &other);
		DynamicLLVM::LLVMDisposeMemoryBuffer(buffer);
		if (failed) {
			throw std::runtime_error("Failed to parse the bitcode of function " + name);
		}
		meterModule(other);
		// the linker takes the other module over, whether it succeeds or not
		if (DynamicLLVM::LLVMLinkModules2(_module, other)) {
			throw std::runtime_error("Failed to link function " + name + " into the module of the function that calls it");
		}
	}

	// Links the visible functions the module refers to, and the ones they refer to, and points the references at them.
	// With a call through an address, every candidate is linked. Returns the names of the referenced functions that
	// could not be linked.
	std::set<std::string> link(bool throughAddresses) {
		if (throughAddresses) {
			for (auto& [name, linkable]: _link.linkable) {
				if (isCandidate(name)) {
					linkOne(name);
				}
			}
		}
		// one reference at a time, and the module looked at again after each: linking a module can replace the
		// declarations it resolves
		std::set<std::string> missing;
		std::set<std::string> skipped;
		while (true) {
			LLVMValueRef declaration = nullptr;
			std::string name;
			for (auto function: reachable()) {
				if (!DynamicLLVM::LLVMIsDeclaration(function) || skipped.count(nameOf(function))) {
					continue;
				}
				name = referencedName(function);
				if (!name.empty()) {
					declaration = function;
					break;
				}
			}
			if (!declaration) {
				break;
			}
			if (_link.linkable.count(name) && !_linked.count(name)) {
				linkOne(name);
				continue;
			}
			auto definition = DynamicLLVM::LLVMGetNamedFunction(_module, name.c_str());
			if (definition && definition != declaration && !DynamicLLVM::LLVMIsDeclaration(definition)) {
				if (DynamicLLVM::LLVMGlobalGetValueType(declaration) != DynamicLLVM::LLVMGlobalGetValueType(definition))
					throw std::invalid_argument("The linked definition of " + name + " has a different function type");
				DynamicLLVM::LLVMReplaceAllUsesWith(declaration, definition);
				DynamicLLVM::LLVMDeleteFunction(declaration);
				continue;
			}
			missing.insert(name);
			skipped.insert(nameOf(declaration));
		}

		std::unordered_map<uint64_t, std::string> taken;
		for (auto& name: _linked) {
			if (!isCandidate(name)) {
				continue;
			}
			auto function = DynamicLLVM::LLVMGetNamedFunction(_module, name.c_str());
			if (!function || DynamicLLVM::LLVMIsDeclaration(function)) {
				continue;
			}
			auto address = Iridium::visibleFunctionAddress(name);
			auto [it, inserted] = taken.emplace(address, name);
			if (!inserted) {
				throw std::runtime_error("Visible functions " + it->second + " and " + name + " have the same function table value");
			}
			_visible.emplace_back(function, address);
		}
		return missing;
	}

	// Replaces each use of a visible function's address as a value by its function table value.
	void replaceAddressUses() {
		auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(_context);
		for (auto& [function, address]: _visible) {
			std::vector<std::pair<LLVMValueRef, unsigned>> operands;
			for (auto use = DynamicLLVM::LLVMGetFirstUse(function); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
				auto user = DynamicLLVM::LLVMGetUser(use);
				if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
					// a constant that holds the address (a table in constant memory) is not rewritten
					continue;
				}
				auto count = DynamicLLVM::LLVMGetNumOperands(user);
				bool isCall = DynamicLLVM::LLVMGetInstructionOpcode(user) == LLVMCall;
				for (int i = 0; i < count; ++i) {
					// the callee of a call is its last operand
					if (DynamicLLVM::LLVMGetOperand(user, i) == function && !(isCall && i == count - 1)) {
						operands.emplace_back(user, i);
					}
				}
			}
			auto value = DynamicLLVM::LLVMConstIntToPtr(DynamicLLVM::LLVMConstInt(int64Type, address, false), DynamicLLVM::LLVMTypeOf(function));
			for (auto& [user, index]: operands) {
				DynamicLLVM::LLVMSetOperand(user, index, value);
			}
		}
	}

	LLVMValueRef dispatcher(LLVMTypeRef functionType) {
		auto found = _dispatchers.find(functionType);
		if (found != _dispatchers.end()) {
			return found->second;
		}
		auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(_context);
		auto returnType = DynamicLLVM::LLVMGetReturnType(functionType);
		bool returnsVoid = DynamicLLVM::LLVMGetTypeKind(returnType) == LLVMVoidTypeKind;
		std::vector<LLVMTypeRef> params(DynamicLLVM::LLVMCountParamTypes(functionType));
		DynamicLLVM::LLVMGetParamTypes(functionType, params.data());
		params.insert(params.begin(), int64Type);
		auto dispatchType = DynamicLLVM::LLVMFunctionType(returnType, params.data(), params.size(), false);
		std::string name = "iridium.dispatch." + std::to_string(_dispatchers.size());
		auto dispatch = DynamicLLVM::LLVMAddFunction(_module, name.c_str(), dispatchType);
		DynamicLLVM::LLVMSetLinkage(dispatch, LLVMInternalLinkage);

		std::vector<std::pair<LLVMValueRef, uint64_t>> candidates;
		for (auto& [function, address]: _visible) {
			if (DynamicLLVM::LLVMGlobalGetValueType(function) == functionType) {
				candidates.emplace_back(function, address);
			}
		}

		auto builder = DynamicLLVM::LLVMCreateBuilderInContext(_context);
		auto entry = DynamicLLVM::LLVMAppendBasicBlockInContext(_context, dispatch, "entry");
		auto none = DynamicLLVM::LLVMAppendBasicBlockInContext(_context, dispatch, "none");
		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, entry);
		auto choice = DynamicLLVM::LLVMBuildSwitch(builder, DynamicLLVM::LLVMGetParam(dispatch, 0), none, candidates.size());
		std::vector<LLVMValueRef> arguments(params.size() - 1);
		for (size_t i = 0; i < arguments.size(); ++i) {
			arguments[i] = DynamicLLVM::LLVMGetParam(dispatch, i + 1);
		}
		for (auto& [function, address]: candidates) {
			auto block = DynamicLLVM::LLVMAppendBasicBlockInContext(_context, dispatch, "call");
			DynamicLLVM::LLVMAddCase(choice, DynamicLLVM::LLVMConstInt(int64Type, address, false), block);
			DynamicLLVM::LLVMPositionBuilderAtEnd(builder, block);
			auto call = DynamicLLVM::LLVMBuildCall2(builder, functionType, function, arguments.data(), arguments.size(), "");
			DynamicLLVM::LLVMSetInstructionCallConv(call, DynamicLLVM::LLVMGetFunctionCallConv(function));
			if (returnsVoid) {
				DynamicLLVM::LLVMBuildRetVoid(builder);
			} else {
				DynamicLLVM::LLVMBuildRet(builder, call);
			}
		}
		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, none);
		if (returnsVoid) {
			DynamicLLVM::LLVMBuildRetVoid(builder);
		} else {
			DynamicLLVM::LLVMBuildRet(builder, DynamicLLVM::LLVMGetUndef(returnType));
		}
		DynamicLLVM::LLVMDisposeBuilder(builder);
		_dispatchers.emplace(functionType, dispatch);
		return dispatch;
	}

	// The called address as a 64-bit integer. A function address is a pointer the translation has no type for (it
	// points at no memory), so the integer is read where the address is: a load of the address from memory becomes a
	// load of the integer, a choice between addresses a choice between integers, and a constant address its number.
	LLVMValueRef addressOf(LLVMBuilderRef builder, LLVMValueRef value, unsigned depth = 0) {
		auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(_context);
		// the number replaceAddressUses gave the address of a visible function
		if (DynamicLLVM::LLVMGetValueKind(value) == LLVMConstantExprValueKind && DynamicLLVM::LLVMGetConstOpcode(value) == LLVMIntToPtr) {
			auto number = DynamicLLVM::LLVMGetOperand(value, 0);
			if (DynamicLLVM::LLVMTypeOf(number) == int64Type) {
				return number;
			}
		}
		if (depth < 16 && DynamicLLVM::LLVMGetValueKind(value) == LLVMInstructionValueKind) {
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(value);
			if (opcode == LLVMLoad) {
				auto builder2 = DynamicLLVM::LLVMCreateBuilderInContext(_context);
				DynamicLLVM::LLVMPositionBuilderBefore(builder2, value);
				auto load = DynamicLLVM::LLVMBuildLoad2(builder2, int64Type, DynamicLLVM::LLVMGetOperand(value, 0), "");
				DynamicLLVM::LLVMSetAlignment(load, DynamicLLVM::LLVMGetAlignment(value));
				DynamicLLVM::LLVMDisposeBuilder(builder2);
				return load;
			}
			if (opcode == LLVMIntToPtr && DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(value, 0)) == int64Type) {
				return DynamicLLVM::LLVMGetOperand(value, 0);
			}
			if (opcode == LLVMBitCast && DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(value, 0)) == DynamicLLVM::LLVMTypeOf(value)) {
				return addressOf(builder, DynamicLLVM::LLVMGetOperand(value, 0), depth + 1);
			}
			if (opcode == LLVMSelect) {
				auto builder2 = DynamicLLVM::LLVMCreateBuilderInContext(_context);
				auto a = addressOf(builder, DynamicLLVM::LLVMGetOperand(value, 1), depth + 1);
				auto b = addressOf(builder, DynamicLLVM::LLVMGetOperand(value, 2), depth + 1);
				DynamicLLVM::LLVMPositionBuilderBefore(builder2, value);
				auto choice = DynamicLLVM::LLVMBuildSelect(builder2, DynamicLLVM::LLVMGetOperand(value, 0), a, b, "");
				DynamicLLVM::LLVMDisposeBuilder(builder2);
				return choice;
			}
		}
		return DynamicLLVM::LLVMBuildPtrToInt(builder, value, int64Type, "");
	}

	// Whether `type` is or holds a function address (a pointer in address space 0, which is also what a pointer to
	// thread memory is), and the type with the 64-bit integer of the same size and alignment in its place.
	LLVMTypeRef withAddressesAsIntegers(LLVMTypeRef type, bool& changed) {
		auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(_context);
		switch (DynamicLLVM::LLVMGetTypeKind(type)) {
			case LLVMPointerTypeKind:
				if (DynamicLLVM::LLVMGetPointerAddressSpace(type) == 0) {
					changed = true;
					return int64Type;
				}
				return type;
			case LLVMArrayTypeKind: {
				auto element = withAddressesAsIntegers(DynamicLLVM::LLVMGetElementType(type), changed);
				return changed ? DynamicLLVM::LLVMArrayType(element, DynamicLLVM::LLVMGetArrayLength(type)) : type;
			}
			case LLVMStructTypeKind: {
				std::vector<LLVMTypeRef> elements(DynamicLLVM::LLVMCountStructElementTypes(type));
				DynamicLLVM::LLVMGetStructElementTypes(type, elements.data());
				bool any = false;
				for (auto& element: elements) {
					element = withAddressesAsIntegers(element, any);
				}
				if (!any) {
					return type;
				}
				changed = true;
				return DynamicLLVM::LLVMStructTypeInContext(_context, elements.data(), elements.size(), DynamicLLVM::LLVMIsPackedStruct(type));
			}
			default:
				return type;
		}
	}

	// Whether `value`, stored where a function address is kept, is one: a visible function's number, no address, or
	// an address read from memory (a table entry, or another such slot).
	static bool isFunctionAddressValue(LLVMValueRef value) {
		auto kind = DynamicLLVM::LLVMGetValueKind(value);
		if (kind == LLVMConstantPointerNullValueKind || kind == LLVMUndefValueValueKind || kind == LLVMPoisonValueValueKind) {
			return true;
		}
		if (kind == LLVMConstantExprValueKind) {
			return DynamicLLVM::LLVMGetConstOpcode(value) == LLVMIntToPtr;
		}
		return kind == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(value) == LLVMLoad;
	}

	// Collects the loads and stores of a pointer in address space 0 through `address` (the variable or an element
	// of it), and returns false when the variable is used otherwise, or holds such a pointer that is no function
	// address: a pointer stored or loaded that is used as something else than a called address.
	bool collectAddressSlotUses(LLVMValueRef address, std::vector<LLVMValueRef>& loads, std::vector<LLVMValueRef>& stores, std::vector<LLVMValueRef>& elements, unsigned depth = 0) {
		if (depth > 8) {
			return false;
		}
		for (auto use = DynamicLLVM::LLVMGetFirstUse(address); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
				return false;
			}
			switch (DynamicLLVM::LLVMGetInstructionOpcode(user)) {
				case LLVMGetElementPtr:
					if (DynamicLLVM::LLVMGetOperand(user, 0) != address || !collectAddressSlotUses(user, loads, stores, elements, depth + 1)) {
						return false;
					}
					elements.push_back(user);
					break;
				case LLVMLoad: {
					auto type = DynamicLLVM::LLVMTypeOf(user);
					if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMPointerTypeKind) {
						if (DynamicLLVM::LLVMGetPointerAddressSpace(type) != 0) {
							return false;
						}
						loads.push_back(user);
					}
				} break;
				case LLVMStore: {
					auto value = DynamicLLVM::LLVMGetOperand(user, 0);
					if (value == address) {
						return false;
					}
					auto type = DynamicLLVM::LLVMTypeOf(value);
					if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMPointerTypeKind) {
						if (DynamicLLVM::LLVMGetPointerAddressSpace(type) != 0 || !isFunctionAddressValue(value)) {
							return false;
						}
						stores.push_back(user);
					} else if (DynamicLLVM::LLVMGetTypeKind(type) != LLVMIntegerTypeKind && DynamicLLVM::LLVMGetTypeKind(type) != LLVMFloatTypeKind &&
						DynamicLLVM::LLVMGetTypeKind(type) != LLVMHalfTypeKind) {
						return false;
					}
				} break;
				case LLVMCall: {
					// the markers of where the variable is used, which do not depend on its type
					auto callee = DynamicLLVM::LLVMGetCalledValue(user);
					if (DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind || nameOf(callee).rfind("llvm.lifetime.", 0) != 0) {
						return false;
					}
				} break;
				default:
					return false;
			}
		}
		return true;
	}

	// Whether every use of `value` (a function address read from a slot) is a call through it, a choice of such
	// addresses that is called, or a store of it into another slot.
	static bool usedOnlyAsCalledAddress(LLVMValueRef value, unsigned depth = 0) {
		if (depth > 8) {
			return false;
		}
		for (auto use = DynamicLLVM::LLVMGetFirstUse(value); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
				return false;
			}
			switch (DynamicLLVM::LLVMGetInstructionOpcode(user)) {
				case LLVMCall:
					if (DynamicLLVM::LLVMGetCalledValue(user) != value) {
						return false;
					}
					break;
				case LLVMSelect:
					if (DynamicLLVM::LLVMGetOperand(user, 0) == value || !usedOnlyAsCalledAddress(user, depth + 1)) {
						return false;
					}
					break;
				case LLVMStore:
					if (DynamicLLVM::LLVMGetOperand(user, 0) != value) {
						return false;
					}
					break;
				default:
					return false;
			}
		}
		return true;
	}

	// A local variable that keeps function addresses (an array of them, or a structure with one) keeps their numbers
	// instead: the translation has no type for a function address, but has one for the integer. A variable that
	// keeps a pointer to thread memory is left as it is.
	void keepFunctionAddressesAsIntegers() {
		auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(_context);
		std::vector<LLVMValueRef> variables;
		for (auto function: reachable()) {
			for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
				for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
					if (DynamicLLVM::LLVMGetInstructionOpcode(inst) == LLVMAlloca) {
						variables.push_back(inst);
					}
				}
			}
		}
		auto builder = DynamicLLVM::LLVMCreateBuilderInContext(_context);
		for (auto variable: variables) {
			bool changed = false;
			auto integerType = withAddressesAsIntegers(DynamicLLVM::LLVMGetAllocatedType(variable), changed);
			std::vector<LLVMValueRef> loads, stores, elements;
			if (!changed || !collectAddressSlotUses(variable, loads, stores, elements) || loads.empty()) {
				continue;
			}
			bool onlyCalled = true;
			for (auto load: loads) {
				onlyCalled = onlyCalled && usedOnlyAsCalledAddress(load);
			}
			if (!onlyCalled) {
				continue;
			}
			DynamicLLVM::LLVMPositionBuilderBefore(builder, variable);
			auto replacement = DynamicLLVM::LLVMBuildAlloca(builder, integerType, "");
			DynamicLLVM::LLVMSetAlignment(replacement, DynamicLLVM::LLVMGetAlignment(variable));
			DynamicLLVM::LLVMReplaceAllUsesWith(variable, replacement);
			DynamicLLVM::LLVMInstructionEraseFromParent(variable);
			// the element addresses are computed with the integer in place of the address too (the same offsets),
			// the outermost first, whose replacement the ones computed from it then use
			for (auto it = elements.rbegin(); it != elements.rend(); ++it) {
				auto element = *it;
				bool elementChanged = false;
				auto sourceType = withAddressesAsIntegers(DynamicLLVM::LLVMGetGEPSourceElementType(element), elementChanged);
				if (!elementChanged) {
					continue;
				}
				std::vector<LLVMValueRef> indices;
				for (int i = 1; i < DynamicLLVM::LLVMGetNumOperands(element); ++i) {
					indices.push_back(DynamicLLVM::LLVMGetOperand(element, i));
				}
				DynamicLLVM::LLVMPositionBuilderBefore(builder, element);
				auto rebuilt = DynamicLLVM::LLVMBuildGEP2(builder, sourceType, DynamicLLVM::LLVMGetOperand(element, 0), indices.data(), indices.size(), "");
				DynamicLLVM::LLVMReplaceAllUsesWith(element, rebuilt);
				DynamicLLVM::LLVMInstructionEraseFromParent(element);
			}
			for (auto store: stores) {
				DynamicLLVM::LLVMPositionBuilderBefore(builder, store);
				auto number = addressOf(builder, DynamicLLVM::LLVMGetOperand(store, 0));
				auto old = DynamicLLVM::LLVMGetOperand(store, 0);
				DynamicLLVM::LLVMSetOperand(store, 0, number);
				eraseIfUnused(old);
			}
			for (auto load: loads) {
				DynamicLLVM::LLVMPositionBuilderBefore(builder, load);
				auto number = DynamicLLVM::LLVMBuildLoad2(builder, int64Type, DynamicLLVM::LLVMGetOperand(load, 0), "");
				DynamicLLVM::LLVMSetAlignment(number, DynamicLLVM::LLVMGetAlignment(load));
				auto address = DynamicLLVM::LLVMBuildIntToPtr(builder, number, DynamicLLVM::LLVMTypeOf(load), "");
				DynamicLLVM::LLVMReplaceAllUsesWith(load, address);
				DynamicLLVM::LLVMInstructionEraseFromParent(load);
			}
		}
		DynamicLLVM::LLVMDisposeBuilder(builder);
	}

	void lowerTableLookups() {
		// QUIRK: AIR reads a visible function table entry through an intrinsic taking the table and an unsigned index.
		// Evidence: stitch-3.0.metallib and stitch-3.2.metallib. Test: function-stitching.
		auto intrinsic = DynamicLLVM::LLVMGetNamedFunction(_module, "air.get_function_pointer_visible_function_table");
		if (!intrinsic || !DynamicLLVM::LLVMIsDeclaration(intrinsic)) return;

		std::unique_ptr<LLVMOpaqueBuilder, void(*)(LLVMBuilderRef)> builder(DynamicLLVM::LLVMCreateBuilderInContext(_context),
			[](LLVMBuilderRef value) { DynamicLLVM::LLVMDisposeBuilder(value); });
		auto addressType = DynamicLLVM::LLVMInt64TypeInContext(_context);
		while (auto use = DynamicLLVM::LLVMGetFirstUse(intrinsic)) {
			auto call = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(call) != LLVMInstructionValueKind
				|| DynamicLLVM::LLVMGetInstructionOpcode(call) != LLVMCall
				|| DynamicLLVM::LLVMGetCalledValue(call) != intrinsic || DynamicLLVM::LLVMGetNumArgOperands(call) != 2)
				throw std::invalid_argument("Invalid visible function table lookup");
			auto table = DynamicLLVM::LLVMGetOperand(call, 0);
			auto index = DynamicLLVM::LLVMGetOperand(call, 1);
			auto tableType = DynamicLLVM::LLVMTypeOf(table);
			auto indexType = DynamicLLVM::LLVMTypeOf(index);
			auto resultType = DynamicLLVM::LLVMTypeOf(call);
			if (DynamicLLVM::LLVMGetTypeKind(tableType) != LLVMPointerTypeKind || DynamicLLVM::LLVMGetPointerAddressSpace(tableType) != 1
				|| DynamicLLVM::LLVMGetTypeKind(indexType) != LLVMIntegerTypeKind || DynamicLLVM::LLVMGetIntTypeWidth(indexType) != 32
				|| DynamicLLVM::LLVMGetTypeKind(resultType) != LLVMPointerTypeKind || DynamicLLVM::LLVMGetPointerAddressSpace(resultType) != 0)
				throw std::invalid_argument("Invalid types in visible function table lookup");
			DynamicLLVM::LLVMPositionBuilderBefore(builder.get(), call);
			auto offset = DynamicLLVM::LLVMBuildZExt(builder.get(), index, addressType, "");
			auto slot = DynamicLLVM::LLVMBuildGEP2(builder.get(), addressType, table, &offset, 1, "");
			auto number = DynamicLLVM::LLVMBuildLoad2(builder.get(), addressType, slot, "");
			DynamicLLVM::LLVMSetAlignment(number, 8);
			auto pointer = DynamicLLVM::LLVMBuildIntToPtr(builder.get(), number, resultType, "");
			DynamicLLVM::LLVMReplaceAllUsesWith(call, pointer);
			DynamicLLVM::LLVMInstructionEraseFromParent(call);
		}
	}

	void dispatchIndirectCalls() {
		std::vector<LLVMValueRef> calls;
		for (auto function = DynamicLLVM::LLVMGetFirstFunction(_module); function; function = DynamicLLVM::LLVMGetNextFunction(function)) {
			for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
				for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
					if (isIndirectCall(inst)) {
						calls.push_back(inst);
					}
				}
			}
		}
		auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(_context);
		auto builder = DynamicLLVM::LLVMCreateBuilderInContext(_context);
		for (auto call: calls) {
			auto functionType = DynamicLLVM::LLVMGetCalledFunctionType(call);
			if (DynamicLLVM::LLVMIsFunctionVarArg(functionType)) {
				throw std::runtime_error("Indirect call of a variadic function type");
			}
			auto dispatch = dispatcher(functionType);
			DynamicLLVM::LLVMPositionBuilderBefore(builder, call);
			std::vector<LLVMValueRef> arguments;
			auto callee = DynamicLLVM::LLVMGetCalledValue(call);
			arguments.push_back(addressOf(builder, callee));
			auto count = DynamicLLVM::LLVMGetNumArgOperands(call);
			for (unsigned i = 0; i < count; ++i) {
				arguments.push_back(DynamicLLVM::LLVMGetOperand(call, i));
			}
			auto replacement = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(dispatch), dispatch, arguments.data(), arguments.size(), "");
			if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMGetReturnType(functionType)) != LLVMVoidTypeKind) {
				DynamicLLVM::LLVMReplaceAllUsesWith(call, replacement);
			}
			DynamicLLVM::LLVMInstructionEraseFromParent(call);
			eraseIfUnused(callee);
		}
		DynamicLLVM::LLVMDisposeBuilder(builder);
	}

	// Erases an address computation that nothing uses any more (the addresses addressOf read as integers).
	static void eraseIfUnused(LLVMValueRef value, unsigned depth = 0) {
		if (depth > 16 || DynamicLLVM::LLVMGetValueKind(value) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetFirstUse(value)) {
			return;
		}
		auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(value);
		if (opcode != LLVMLoad && opcode != LLVMSelect && opcode != LLVMIntToPtr && opcode != LLVMBitCast) {
			return;
		}
		std::vector<LLVMValueRef> operands;
		if (opcode == LLVMSelect) {
			operands = { DynamicLLVM::LLVMGetOperand(value, 1), DynamicLLVM::LLVMGetOperand(value, 2) };
		} else if (opcode == LLVMBitCast) {
			operands = { DynamicLLVM::LLVMGetOperand(value, 0) };
		}
		DynamicLLVM::LLVMInstructionEraseFromParent(value);
		for (auto operand: operands) {
			eraseIfUnused(operand, depth + 1);
		}
	}

	// Replaces each call of a visible function that is not linked with an undefined value.
	void dropMissingCalls() {
		std::vector<LLVMValueRef> calls;
		for (auto function = DynamicLLVM::LLVMGetFirstFunction(_module); function; function = DynamicLLVM::LLVMGetNextFunction(function)) {
			if (!DynamicLLVM::LLVMIsDeclaration(function) || referencedName(function).empty()) {
				continue;
			}
			for (auto use = DynamicLLVM::LLVMGetFirstUse(function); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
				auto user = DynamicLLVM::LLVMGetUser(use);
				if (DynamicLLVM::LLVMGetValueKind(user) == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(user) == LLVMCall &&
					DynamicLLVM::LLVMGetCalledValue(user) == function) {
					calls.push_back(user);
				}
			}
		}
		for (auto call: calls) {
			auto type = DynamicLLVM::LLVMTypeOf(call);
			if (DynamicLLVM::LLVMGetTypeKind(type) != LLVMVoidTypeKind) {
				DynamicLLVM::LLVMReplaceAllUsesWith(call, DynamicLLVM::LLVMGetUndef(type));
			}
			DynamicLLVM::LLVMInstructionEraseFromParent(call);
		}
	}

public:
	FunctionPointerResolver(LLVMModuleRef module, const std::string& entry, const Iridium::AIR::LinkContext& link):
		_module(module),
		_context(DynamicLLVM::LLVMGetModuleContext(module)),
		_link(link),
		_entry(entry)
	{}

	// the names of the visible functions the module calls directly that are not linked
	std::set<std::string> missing;
	bool throughAddresses = false;

	void run() {
		lowerTableLookups();
		throughAddresses = callsThroughAddresses();
		missing = link(throughAddresses);
		replaceAddressUses();
		if (throughAddresses) {
			keepFunctionAddressesAsIntegers();
			dispatchIndirectCalls();
		}
		if (!missing.empty()) {
			dropMissingCalls();
		}
	}
};

// Checks the calls reachable from the kernel and marks the called functions so that the always-inline pass
// expands them (including the ones the compiler marked noinline).
void prepareCallsForInlining(LLVMModuleRef module, LLVMValueRef kernel) {
	CallGraphWalk walk;
	walk.context = DynamicLLVM::LLVMGetModuleContext(module);
	walk.visit(kernel, 0);

	if (walk.inlinedCalls.empty()) {
		return;
	}

	auto noinline = DynamicLLVM::LLVMGetEnumAttributeKindForName("noinline", 8);
	auto alwaysinline = DynamicLLVM::LLVMGetEnumAttributeKindForName("alwaysinline", 12);
	auto always = DynamicLLVM::LLVMCreateEnumAttribute(walk.context, alwaysinline, 0);
	for (auto& [call, callee]: walk.inlinedCalls) {
		DynamicLLVM::LLVMRemoveEnumAttributeAtIndex(callee, LLVMAttributeFunctionIndex, noinline);
		DynamicLLVM::LLVMAddAttributeAtIndex(callee, LLVMAttributeFunctionIndex, always);
		DynamicLLVM::LLVMRemoveCallSiteEnumAttribute(call, LLVMAttributeFunctionIndex, noinline);
	}
}

// Ends every block of `function` that ends in unreachable with a return instead. Such a block follows a call that
// does not come back, like discard_fragment, whose translation ends the SPIR-V block, so the return is never reached
// (and reaching unreachable would be undefined anyway). With unreachable, the block leaves the function at no exit,
// and the control flow passes treat it as a dead end: a selection that branches to it is left without a merge block
// where its other path rejoins, which SPIR-V does not allow. A return makes the passes merge it like any other path.
void returnFromUnreachableBlocks(LLVMModuleRef module, LLVMValueRef function) {
	auto returnType = DynamicLLVM::LLVMGetReturnType(DynamicLLVM::LLVMGlobalGetValueType(function));
	bool returnsVoid = DynamicLLVM::LLVMGetTypeKind(returnType) == LLVMVoidTypeKind;
	LLVMBuilderRef builder = nullptr;
	for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
		auto terminator = DynamicLLVM::LLVMGetLastInstruction(block);
		if (!terminator || DynamicLLVM::LLVMGetInstructionOpcode(terminator) != LLVMUnreachable) {
			continue;
		}
		if (!builder) {
			builder = DynamicLLVM::LLVMCreateBuilderInContext(DynamicLLVM::LLVMGetModuleContext(module));
		}
		DynamicLLVM::LLVMPositionBuilderBefore(builder, terminator);
		if (returnsVoid) {
			DynamicLLVM::LLVMBuildRetVoid(builder);
		} else {
			DynamicLLVM::LLVMBuildRet(builder, DynamicLLVM::LLVMGetUndef(returnType));
		}
		DynamicLLVM::LLVMInstructionEraseFromParent(terminator);
	}
	if (builder) {
		DynamicLLVM::LLVMDisposeBuilder(builder);
	}
}

}

// Simdgroup matrices. AIR holds an 8x8 matrix in a 64-component vector; the translation gives every thread of the
// simdgroup the whole matrix (element r * 8 + c is row r, column c), so a load or a store is a plain access of each
// element, and a multiplication needs no exchange between threads. Every thread of a simdgroup takes part in the
// matrix functions with the same operands, so each one computes the same matrix.
static constexpr unsigned simdgroupMatrixElements = 64;

static bool isSimdgroupMatrixType(LLVMTypeRef type) {
	return DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind && DynamicLLVM::LLVMGetVectorSize(type) == simdgroupMatrixElements;
}

// The internal function a thread_elements() access of a matrix becomes (see lowerSimdgroupMatrixMemory).
static constexpr std::string_view simdgroupMatrixThreadElement = "iridium.simdgroup_matrix_thread_element";

// the last index of Metal's threadgroup memory argument table
static constexpr size_t maxThreadgroupArgumentIndex = 30;

// Rewrites the simdgroup matrix loads and stores of `function` into accesses of each element, which are translated
// like any other access through their pointer (device, constant, threadgroup or thread memory alike):
// air.simdgroup_matrix_8x8_load(pointer, size, strides, origin) and ..._store(matrix, pointer, size, strides, origin)
// access row r, column c at element (origin.x + c) * strides.x + (origin.y + r) * strides.y of the pointer (a
// transposed access swaps the strides and the origin). An extraction of an element from a matrix that was there
// before, MSL's thread_elements(), becomes a call of simdgroupMatrixThreadElement.
static void lowerSimdgroupMatrixMemory(LLVMModuleRef module, LLVMValueRef function) {
	auto nameOf = [](LLVMValueRef value) {
		size_t length = 0;
		auto name = DynamicLLVM::LLVMGetValueName2(value, &length);
		return std::string_view(name ? name : "", length);
	};
	std::vector<LLVMValueRef> accesses, extracts;
	for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(inst);
			if (opcode == LLVMExtractElement && isSimdgroupMatrixType(DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0)))) {
				extracts.push_back(inst);
				continue;
			}
			if (opcode != LLVMCall) {
				continue;
			}
			auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
			if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind) {
				continue;
			}
			auto name = nameOf(callee);
			if (name.rfind("air.simdgroup_matrix_8x8_load.", 0) == 0 || name.rfind("air.simdgroup_matrix_8x8_store.", 0) == 0) {
				accesses.push_back(inst);
			}
		}
	}
	if (accesses.empty() && extracts.empty()) {
		return;
	}

	auto context = DynamicLLVM::LLVMGetModuleContext(module);
	auto int32Type = DynamicLLVM::LLVMInt32TypeInContext(context);
	auto int64Type = DynamicLLVM::LLVMInt64TypeInContext(context);
	auto builder = DynamicLLVM::LLVMCreateBuilderInContext(context);

	for (auto extract: extracts) {
		auto matrix = DynamicLLVM::LLVMGetOperand(extract, 0);
		auto elementType = DynamicLLVM::LLVMGetElementType(DynamicLLVM::LLVMTypeOf(matrix));
		LLVMTypeRef parameters[] = { DynamicLLVM::LLVMTypeOf(matrix), int64Type };
		auto calleeType = DynamicLLVM::LLVMFunctionType(elementType, parameters, 2, false);
		std::string calleeName = std::string(simdgroupMatrixThreadElement) + "." + std::to_string(DynamicLLVM::LLVMGetTypeKind(elementType));
		auto callee = DynamicLLVM::LLVMGetNamedFunction(module, calleeName.c_str());
		if (!callee) {
			callee = DynamicLLVM::LLVMAddFunction(module, calleeName.c_str(), calleeType);
		}
		DynamicLLVM::LLVMPositionBuilderBefore(builder, extract);
		auto index = DynamicLLVM::LLVMGetOperand(extract, 1);
		if (DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(index)) != 64) {
			if (!DynamicLLVM::LLVMIsAConstantInt(index)) {
				throw std::runtime_error("a simdgroup matrix element is taken with an index narrower than 64 bits");
			}
			index = DynamicLLVM::LLVMConstInt(int64Type, DynamicLLVM::LLVMConstIntGetZExtValue(index), false);
		}
		LLVMValueRef arguments[] = { matrix, index };
		auto call = DynamicLLVM::LLVMBuildCall2(builder, calleeType, callee, arguments, 2, "");
		DynamicLLVM::LLVMReplaceAllUsesWith(extract, call);
		DynamicLLVM::LLVMInstructionEraseFromParent(extract);
	}

	for (auto call: accesses) {
		bool store = nameOf(DynamicLLVM::LLVMGetCalledValue(call)).rfind("air.simdgroup_matrix_8x8_store.", 0) == 0;
		unsigned first = store ? 1 : 0;
		if (DynamicLLVM::LLVMGetNumArgOperands(call) != first + 4) {
			throw std::runtime_error("a simdgroup matrix load or store with an unexpected number of operands");
		}
		auto matrixType = store ? DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(call, 0)) : DynamicLLVM::LLVMTypeOf(call);
		if (!isSimdgroupMatrixType(matrixType)) {
			throw std::runtime_error("a simdgroup matrix load or store of something other than an 8x8 matrix");
		}
		auto elementType = DynamicLLVM::LLVMGetElementType(matrixType);
		unsigned elementSize = DynamicLLVM::LLVMGetTypeKind(elementType) == LLVMHalfTypeKind ? 2 : 4;
		auto pointer = DynamicLLVM::LLVMGetOperand(call, first);
		auto strides = DynamicLLVM::LLVMGetOperand(call, first + 2);
		auto origin = DynamicLLVM::LLVMGetOperand(call, first + 3);
		DynamicLLVM::LLVMPositionBuilderBefore(builder, call);
		auto component = [&](LLVMValueRef vector, unsigned index) {
			return DynamicLLVM::LLVMBuildExtractElement(builder, vector, DynamicLLVM::LLVMConstInt(int32Type, index, false), "");
		};
		auto strideX = component(strides, 0), strideY = component(strides, 1);
		auto originX = component(origin, 0), originY = component(origin, 1);
		auto matrix = store ? DynamicLLVM::LLVMGetOperand(call, 0) : DynamicLLVM::LLVMGetUndef(matrixType);
		for (unsigned row = 0; row < 8; ++row) {
			auto rowOffset = DynamicLLVM::LLVMBuildMul(builder, DynamicLLVM::LLVMBuildAdd(builder, originY, DynamicLLVM::LLVMConstInt(int64Type, row, false), ""), strideY, "");
			for (unsigned column = 0; column < 8; ++column) {
				auto columnOffset = DynamicLLVM::LLVMBuildMul(builder, DynamicLLVM::LLVMBuildAdd(builder, originX, DynamicLLVM::LLVMConstInt(int64Type, column, false), ""), strideX, "");
				LLVMValueRef offset = DynamicLLVM::LLVMBuildAdd(builder, rowOffset, columnOffset, "");
				auto address = DynamicLLVM::LLVMBuildGEP2(builder, elementType, pointer, &offset, 1, "");
				auto position = DynamicLLVM::LLVMConstInt(int32Type, row * 8 + column, false);
				if (store) {
					auto value = DynamicLLVM::LLVMBuildExtractElement(builder, matrix, position, "");
					DynamicLLVM::LLVMSetAlignment(DynamicLLVM::LLVMBuildStore(builder, value, address), elementSize);
				} else {
					auto value = DynamicLLVM::LLVMBuildLoad2(builder, elementType, address, "");
					DynamicLLVM::LLVMSetAlignment(value, elementSize);
					matrix = DynamicLLVM::LLVMBuildInsertElement(builder, matrix, value, position, "");
				}
			}
		}
		if (!store) {
			DynamicLLVM::LLVMReplaceAllUsesWith(call, matrix);
		}
		DynamicLLVM::LLVMInstructionEraseFromParent(call);
	}
	DynamicLLVM::LLVMDisposeBuilder(builder);
}

// What a texture intrinsic `name` does to its texture (operand 0), as far as the view of a texture it needs depends on
// it: Sample also stands for a gather, a level-of-detail calculation and a size query.
enum class TextureIntrinsicKind { None, Sample, Read, Write, Query };
static TextureIntrinsicKind textureIntrinsicKind(std::string_view name, std::string_view& rest, bool& depth);

// An array of textures or samplers that a function takes (array<texture2d<float>, N> [[texture(n)]]) is a pointer to memory
// the function does not write. A helper function it was passed to by value, alone or as the member of a structure, reads a
// local copy, which stays in memory when an element is chosen at run time, and a texture has no value that a variable
// could hold. This makes what is loaded from such a copy a load from the argument and removes the copy, so that the passes
// that run afterwards can turn the rest of the structure into values.
//
// A function can also make such an array itself, of textures it takes one by one (texture2d<float> layers[] = { a, b }), and
// choose an element at run time. split() makes the array a variable for each element, so that mem2reg can remove them.
class ArrayCopyForwarder {
	LLVMValueRef _function;
	LLVMTargetDataRef _layout;
	LLVMTypeRef _int64;
	LLVMTypeRef _int32;
	LLVMBuilderRef _builder;

	// An address inside a variable: a constant offset in bytes and indices that are only known at run time.
	struct Address {
		int64_t offset = 0;
		std::vector<std::pair<LLVMValueRef, uint64_t>> steps;
	};
	struct Access {
		LLVMValueRef inst;
		Address address;
		uint64_t size;
	};
	struct Uses {
		std::vector<Access> loads, writes, copiesIn, copiesOut;
	};

	static std::string_view calleeName(LLVMValueRef inst) {
		if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
			return {};
		}
		auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
		if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind) {
			return {};
		}
		size_t length = 0;
		auto name = DynamicLLVM::LLVMGetValueName2(callee, &length);
		return std::string_view(name ? name : "", name ? length : 0);
	}

	// Adds what the getelementptr `inst` adds to an address; false when it cannot be told.
	bool advance(Address& address, LLVMValueRef inst) {
		auto step = [&](LLVMValueRef index, LLVMTypeRef type) {
			if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(index)) != LLVMIntegerTypeKind) {
				return false;
			}
			auto stride = DynamicLLVM::LLVMABISizeOfType(_layout, type);
			if (DynamicLLVM::LLVMIsAConstantInt(index)) {
				address.offset += DynamicLLVM::LLVMConstIntGetSExtValue(index) * static_cast<int64_t>(stride);
			} else {
				address.steps.emplace_back(index, stride);
			}
			return true;
		};
		auto type = DynamicLLVM::LLVMGetGEPSourceElementType(inst);
		const unsigned operands = DynamicLLVM::LLVMGetNumOperands(inst);
		if (operands < 2 || !step(DynamicLLVM::LLVMGetOperand(inst, 1), type)) {
			return false;
		}
		for (unsigned i = 2; i < operands; ++i) {
			auto index = DynamicLLVM::LLVMGetOperand(inst, i);
			auto kind = DynamicLLVM::LLVMGetTypeKind(type);
			if (kind == LLVMArrayTypeKind) {
				type = DynamicLLVM::LLVMGetElementType(type);
				if (!step(index, type)) {
					return false;
				}
			} else if (kind == LLVMStructTypeKind && DynamicLLVM::LLVMIsAConstantInt(index)) {
				auto member = DynamicLLVM::LLVMConstIntGetZExtValue(index);
				address.offset += DynamicLLVM::LLVMOffsetOfElement(_layout, type, member);
				type = DynamicLLVM::LLVMStructGetTypeAtIndex(type, member);
			} else {
				return false;
			}
		}
		return true;
	}

	// Every use of the memory at `pointer`, which is `address` inside a variable; false when one is something else than an
	// access whose place and size are known.
	bool collect(LLVMValueRef pointer, const Address& address, Uses& uses) {
		for (auto use = DynamicLLVM::LLVMGetFirstUse(pointer); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
				return false;
			}
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(user);
			if (opcode == LLVMLoad) {
				uses.loads.push_back(Access { user, address, DynamicLLVM::LLVMABISizeOfType(_layout, DynamicLLVM::LLVMTypeOf(user)) });
			} else if (opcode == LLVMStore) {
				auto value = DynamicLLVM::LLVMGetOperand(user, 0);
				if (value == pointer) {
					return false;
				}
				uses.writes.push_back(Access { user, address, DynamicLLVM::LLVMABISizeOfType(_layout, DynamicLLVM::LLVMTypeOf(value)) });
			} else if (opcode == LLVMBitCast) {
				if (!collect(user, address, uses)) {
					return false;
				}
			} else if (opcode == LLVMGetElementPtr) {
				auto inside = address;
				if (DynamicLLVM::LLVMGetOperand(user, 0) != pointer || !advance(inside, user) || !collect(user, inside, uses)) {
					return false;
				}
			} else {
				auto name = calleeName(user);
				if (name.substr(0, 14) == "llvm.lifetime.") {
					continue;
				}
				if (name.substr(0, 12) != "llvm.memcpy." || !DynamicLLVM::LLVMIsAConstantInt(DynamicLLVM::LLVMGetOperand(user, 2))) {
					return false;
				}
				auto size = DynamicLLVM::LLVMConstIntGetZExtValue(DynamicLLVM::LLVMGetOperand(user, 2));
				if (DynamicLLVM::LLVMGetOperand(user, 0) == pointer) {
					uses.copiesIn.push_back(Access { user, address, size });
				} else {
					uses.copiesOut.push_back(Access { user, address, size });
				}
			}
		}
		return true;
	}

	// The argument of the function, in thread memory that it only reads pointers from, that `pointer` is inside of, and where; or nullptr.
	LLVMValueRef argumentOf(LLVMValueRef pointer, Address& address) {
		while (DynamicLLVM::LLVMGetValueKind(pointer) == LLVMInstructionValueKind) {
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(pointer);
			if (opcode == LLVMGetElementPtr) {
				if (!advance(address, pointer)) {
					return nullptr;
				}
			} else if (opcode != LLVMBitCast) {
				return nullptr;
			}
			pointer = DynamicLLVM::LLVMGetOperand(pointer, 0);
		}
		if (DynamicLLVM::LLVMGetValueKind(pointer) != LLVMArgumentValueKind || DynamicLLVM::LLVMGetPointerAddressSpace(DynamicLLVM::LLVMTypeOf(pointer)) != 0) {
			return nullptr;
		}
		Uses uses;
		if (!collect(pointer, Address {}, uses) || !uses.writes.empty() || !uses.copiesIn.empty()) {
			return nullptr;
		}
		return pointer;
	}

	// Whether the value `load` reads is a pointer: loaded as one, or as an integer that is only made into one.
	static bool loadsPointer(LLVMValueRef load) {
		auto type = DynamicLLVM::LLVMTypeOf(load);
		if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMPointerTypeKind) {
			return true;
		}
		if (DynamicLLVM::LLVMGetTypeKind(type) != LLVMIntegerTypeKind || DynamicLLVM::LLVMGetIntTypeWidth(type) != 64) {
			return false;
		}
		for (auto use = DynamicLLVM::LLVMGetFirstUse(load); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(user) != LLVMIntToPtr) {
				return false;
			}
		}
		return true;
	}

	static bool overlap(const Access& a, const Access& b) {
		// where an access with an index lies is not known
		return !a.address.steps.empty() || !b.address.steps.empty()
			|| (a.address.offset < b.address.offset + static_cast<int64_t>(b.size) && b.address.offset < a.address.offset + static_cast<int64_t>(a.size));
	}

	// Whether `access` begins inside what `copy` writes; an index does not lead out of the array it is one of.
	static bool inside(const Access& access, const Access& copy) {
		return access.address.offset >= copy.address.offset && access.address.offset < copy.address.offset + static_cast<int64_t>(copy.size);
	}

	bool forwardCopy(LLVMValueRef variable) {
		Uses uses;
		if (!collect(variable, Address {}, uses)) {
			return false;
		}
		constexpr int64_t pointerSize = 8;
		for (const auto& copy: uses.copiesIn) {
			Address source;
			auto argument = argumentOf(DynamicLLVM::LLVMGetOperand(copy.inst, 1), source);
			if (!argument || !source.steps.empty() || !copy.address.steps.empty() || source.offset % pointerSize != 0 || copy.address.offset % pointerSize != 0) {
				continue;
			}
			// nothing else writes there, and what is read there is whole pointers
			bool simple = std::none_of(uses.writes.begin(), uses.writes.end(), [&](const Access& write) { return overlap(write, copy); })
				&& std::none_of(uses.copiesIn.begin(), uses.copiesIn.end(), [&](const Access& other) { return other.inst != copy.inst && overlap(other, copy); });
			for (const auto& load: uses.loads) {
				if (!inside(load, copy)) {
					simple = simple && (!load.address.steps.empty() || !overlap(load, copy));
					continue;
				}
				simple = simple && loadsPointer(load.inst) && (load.address.offset - copy.address.offset) % pointerSize == 0
					&& std::all_of(load.address.steps.begin(), load.address.steps.end(), [&](const auto& step) { return step.second % pointerSize == 0; });
			}
			for (const auto& out: uses.copiesOut) {
				simple = simple && (!overlap(out, copy) || (out.address.steps.empty() && inside(out, copy) && (out.address.offset - copy.address.offset) % pointerSize == 0
					&& out.address.offset + out.size <= copy.address.offset + copy.size));
			}
			if (!simple) {
				continue;
			}

			auto pointerType = DynamicLLVM::LLVMTypeOf(argument);
			// the address in the argument of what `access` reads, made before it
			auto forwarded = [&](const Access& access, LLVMTypeRef elementType) {
				DynamicLLVM::LLVMPositionBuilderBefore(_builder, access.inst);
				auto index = DynamicLLVM::LLVMConstInt(_int64, (access.address.offset - copy.address.offset + source.offset) / pointerSize, true);
				for (const auto& [value, stride]: access.address.steps) {
					auto wide = DynamicLLVM::LLVMBuildIntCast2(_builder, value, _int64, true, "");
					if (stride != pointerSize) {
						wide = DynamicLLVM::LLVMBuildMul(_builder, wide, DynamicLLVM::LLVMConstInt(_int64, stride / pointerSize, false), "");
					}
					index = DynamicLLVM::LLVMBuildAdd(_builder, index, wide, "");
				}
				return DynamicLLVM::LLVMBuildGEP2(_builder, elementType, argument, &index, 1, "");
			};
			for (const auto& load: uses.loads) {
				if (!inside(load, copy)) {
					continue;
				}
				auto address = forwarded(load, pointerType);
				if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(load.inst)) == LLVMPointerTypeKind) {
					DynamicLLVM::LLVMSetOperand(load.inst, 0, address);
					continue;
				}
				while (auto use = DynamicLLVM::LLVMGetFirstUse(load.inst)) {
					auto made = DynamicLLVM::LLVMGetUser(use);
					DynamicLLVM::LLVMReplaceAllUsesWith(made, DynamicLLVM::LLVMBuildLoad2(_builder, DynamicLLVM::LLVMTypeOf(made), address, ""));
					DynamicLLVM::LLVMInstructionEraseFromParent(made);
				}
				DynamicLLVM::LLVMInstructionEraseFromParent(load.inst);
			}
			for (const auto& out: uses.copiesOut) {
				if (overlap(out, copy)) {
					DynamicLLVM::LLVMSetOperand(out.inst, 1, forwarded(out, pointerType));
				}
			}
			DynamicLLVM::LLVMInstructionEraseFromParent(copy.inst);
			return true;
		}
		return false;
	}

	// Whether the pointer `value` is a texture or a sampler: an intrinsic takes it as one, directly or after a choice.
	// follows selects and phis to an intrinsic that takes the value as a texture or sampler; Example (#bybylang): fn is_handle(v) { any(u is choice ? is_handle(u) : u is texture_call for u in v.uses) }
	static bool isHandle(LLVMValueRef value, std::unordered_set<LLVMValueRef>& seen) {
		if (!seen.insert(value).second) {
			return false;
		}
		for (auto use = DynamicLLVM::LLVMGetFirstUse(value); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) {
				continue;
			}
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(user);
			if (opcode == LLVMSelect || opcode == LLVMPHI) {
				if (isHandle(user, seen)) {
					return true;
				}
				continue;
			}
			std::string_view rest;
			bool depth = false;
			if (textureIntrinsicKind(calleeName(user), rest, depth) != TextureIntrinsicKind::None) {
				return true;
			}
		}
		return false;
	}

	// Removes what collect() goes through: the addresses made from `pointer`, which nothing accesses any more.
	// erases the users before the address itself; Example (#bybylang): fn erase_all(p) { for u in p.uses { erase_all(u) }; erase(p) }
	static void eraseAddresses(LLVMValueRef pointer) {
		while (auto use = DynamicLLVM::LLVMGetFirstUse(pointer)) {
			eraseAddresses(DynamicLLVM::LLVMGetUser(use));
		}
		DynamicLLVM::LLVMInstructionEraseFromParent(pointer);
	}

	// turns an array of handles into one variable per element; Example (#bybylang): fn split(array) { e = [var() for _ in array]; load a[i] => select(i == k, e[k], ...); store a[i] = v => e[k] = select(i == k, v, e[k]) }
	void splitVariable(LLVMValueRef variable) {
		Uses uses;
		if (!collect(variable, Address {}, uses) || !uses.copiesIn.empty() || !uses.copiesOut.empty() || uses.loads.empty()) {
			return;
		}
		constexpr int64_t pointerSize = 8;
		const auto pointerType = DynamicLLVM::LLVMTypeOf(uses.loads[0].inst);
		if (DynamicLLVM::LLVMGetTypeKind(pointerType) != LLVMPointerTypeKind) {
			return;
		}
		// number of pointers in the array; Example (#bybylang): elements = size_of(array) / 8
		const int64_t elements = DynamicLLVM::LLVMABISizeOfType(_layout, DynamicLLVM::LLVMGetAllocatedType(variable)) / pointerSize;
		// only whole pointers of one type are in it
		auto isElement = [&](const Access& access, LLVMTypeRef type) {
			return type == pointerType && access.address.offset % pointerSize == 0
				&& (!access.address.steps.empty() || (access.address.offset >= 0 && access.address.offset / pointerSize < elements))
				&& std::all_of(access.address.steps.begin(), access.address.steps.end(), [&](const auto& step) { return step.second % pointerSize == 0; });
		};
		std::unordered_set<LLVMValueRef> seen;
		bool handles = false;
		for (const auto& load: uses.loads) {
			if (!isElement(load, DynamicLLVM::LLVMTypeOf(load.inst))) {
				return;
			}
			handles = handles || isHandle(load.inst, seen);
		}
		for (const auto& write: uses.writes) {
			if (!isElement(write, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(write.inst, 0)))) {
				return;
			}
		}
		if (!handles) {
			// addresses, which a variable can hold
			return;
		}

		DynamicLLVM::LLVMPositionBuilderBefore(_builder, variable);
		std::vector<LLVMValueRef> element;
		for (int64_t i = 0; i < elements; ++i) {
			element.push_back(DynamicLLVM::LLVMBuildAlloca(_builder, pointerType, ""));
		}
		// Calls `access` with each element that `address` can be and a function that makes the condition for it from the
		// index, which gives nullptr when it can only be that one.
		// visits the elements that a constant offset plus run-time steps can reach; Example (#bybylang): fn each(address, f) { index = offset + sum(step.value * step.stride); for i reachable by gcd(strides) { f(e[i], index == i) } }
		auto forEachElement = [&](const Address& address, auto&& access) {
			if (address.steps.empty()) {
				access(element[address.offset / pointerSize], []() -> LLVMValueRef { return nullptr; });
				return;
			}
			auto constant = [&](int64_t value) { return DynamicLLVM::LLVMConstInt(_int32, static_cast<uint32_t>(value), false); };
			auto index = constant(address.offset / pointerSize);
			uint64_t stride = 0;
			for (const auto& step: address.steps) {
				auto value = DynamicLLVM::LLVMBuildIntCast2(_builder, step.first, _int32, true, "");
				index = DynamicLLVM::LLVMBuildAdd(_builder, index, DynamicLLVM::LLVMBuildMul(_builder, value, constant(step.second / pointerSize), ""), "");
				// all reachable indexes differ by a multiple of this; Example (#bybylang): stride = gcd(stride, step / 8)
				stride = std::gcd(stride, step.second / pointerSize);
			}
			for (int64_t i = 0; i < elements; ++i) {
				if (stride == 0 || (i - address.offset / pointerSize) % static_cast<int64_t>(stride) == 0) {
					access(element[i], [&]() { return DynamicLLVM::LLVMBuildICmp(_builder, LLVMIntEQ, index, constant(i), ""); });
				}
			}
		};
		for (const auto& load: uses.loads) {
			DynamicLLVM::LLVMPositionBuilderBefore(_builder, load.inst);
			LLVMValueRef loaded = nullptr;
			forEachElement(load.address, [&](LLVMValueRef from, auto&& isChosen) {
				auto value = DynamicLLVM::LLVMBuildLoad2(_builder, pointerType, from, "");
				loaded = loaded ? DynamicLLVM::LLVMBuildSelect(_builder, isChosen(), value, loaded, "") : value;
			});
			DynamicLLVM::LLVMReplaceAllUsesWith(load.inst, loaded ? loaded : DynamicLLVM::LLVMGetUndef(pointerType));
			DynamicLLVM::LLVMInstructionEraseFromParent(load.inst);
		}
		for (const auto& write: uses.writes) {
			DynamicLLVM::LLVMPositionBuilderBefore(_builder, write.inst);
			auto value = DynamicLLVM::LLVMGetOperand(write.inst, 0);
			forEachElement(write.address, [&](LLVMValueRef to, auto&& isChosen) {
				auto stored = value;
				if (auto chosen = isChosen()) {
					stored = DynamicLLVM::LLVMBuildSelect(_builder, chosen, value, DynamicLLVM::LLVMBuildLoad2(_builder, pointerType, to, ""), "");
				}
				DynamicLLVM::LLVMBuildStore(_builder, stored, to);
			});
			DynamicLLVM::LLVMInstructionEraseFromParent(write.inst);
		}
		eraseAddresses(variable);
	}

	// all allocas of the function; Example (#bybylang): fn variables() { [i for b in f for i in b if i is alloca] }
	std::vector<LLVMValueRef> variables() {
		std::vector<LLVMValueRef> found;
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(_function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
				if (DynamicLLVM::LLVMGetInstructionOpcode(inst) == LLVMAlloca) {
					found.push_back(inst);
				}
			}
		}
		return found;
	}

public:
	ArrayCopyForwarder(LLVMModuleRef module, LLVMValueRef function):
		_function(function),
		_layout(DynamicLLVM::LLVMGetModuleDataLayout(module)),
		_int64(DynamicLLVM::LLVMInt64TypeInContext(DynamicLLVM::LLVMGetModuleContext(module))),
		_int32(DynamicLLVM::LLVMInt32TypeInContext(DynamicLLVM::LLVMGetModuleContext(module))),
		_builder(DynamicLLVM::LLVMCreateBuilderInContext(DynamicLLVM::LLVMGetModuleContext(module)))
		{}
	ArrayCopyForwarder(const ArrayCopyForwarder&) = delete;
	ArrayCopyForwarder& operator=(const ArrayCopyForwarder&) = delete;
	~ArrayCopyForwarder() {
		DynamicLLVM::LLVMDisposeBuilder(_builder);
	}

	void run() {
		const auto copies = variables();
		// each step removes a copy; one that is copied again leaves a copy of the argument for the next
		for (bool changed = true; changed;) {
			changed = false;
			for (auto variable: copies) {
				while (forwardCopy(variable)) {
					changed = true;
				}
			}
		}
	}

	// splits every variable; Example (#bybylang): for v in variables() { split(v) }
	void split() {
		for (auto variable: variables()) {
			splitVariable(variable);
		}
	}
};

static void keepReinterpretedStorageAsWords(LLVMModuleRef module, LLVMValueRef function, LLVMValueRef imageblock);

Iridium::AIR::Function::Function(Type type, const std::string& name, const void* bitcode, size_t bitcodeSize, const LinkContext* link):
	_name(name),
	_type(type)
{
	TranslationBudget::currentFunction();
	if (bitcode == nullptr || bitcodeSize < 16) {
		throw std::runtime_error("Bitcode buffer too small");
	}
	TranslationBudget::currentBytes(bitcodeSize, "LLVM bitcode buffer");
	const uint8_t* bc = reinterpret_cast<const uint8_t*>(bitcode);
	bool has_bc_magic = (bc[0] == 'B' && bc[1] == 'C' && bc[2] == 0xc0 && bc[3] == 0xde);
	bool has_wrapper_magic = (bc[0] == 0xde && bc[1] == 0xc0 && bc[2] == 0x17 && bc[3] == 0x0b);
	if (!has_bc_magic && !has_wrapper_magic) {
		throw std::runtime_error("Invalid bitcode magic header");
	}

	LLVMModuleRef moduleRef;
	_bitcodeBuffer = LLVMSupport::MemoryBuffer(DynamicLLVM::LLVMCreateMemoryBufferWithMemoryRange(reinterpret_cast<const char*>(bitcode), bitcodeSize, "", false), DynamicLLVM::LLVMDisposeMemoryBuffer);

	if (!_bitcodeBuffer) {
		throw std::runtime_error("Failed to create LLVM memory buffer");
	}

	_context = LLVMSupport::Context(DynamicLLVM::LLVMContextCreate(), DynamicLLVM::LLVMContextDispose);
	DynamicLLVM::LLVMContextSetDiagnosticHandler(_context.get(), keepLLVMDiagnostic, nullptr);
	llvmDiagnostic.clear();
	if (DynamicLLVM::LLVMParseBitcodeInContext2(_context.get(), _bitcodeBuffer.get(), &moduleRef)) {
		throw std::runtime_error("Failed to parse LLVM bitcode: " + llvmDiagnostic);
	}

	_module = LLVMSupport::Module(moduleRef, DynamicLLVM::LLVMDisposeModule);
	meterModule(moduleRef);

	// The library's visible functions that the module calls are linked into it (see FunctionPointerResolver), and
	// helper functions called by the kernel are expanded into it (see prepareCallsForInlining).
	{
		static const LinkContext none;
		FunctionPointerResolver resolver(moduleRef, _name, link ? *link : none);
		resolver.run();
		_externalFunctions.assign(resolver.missing.begin(), resolver.missing.end());
		_callsThroughAddresses = resolver.throughAddresses;
	}
	lowerForceNotCheckedLoads(moduleRef);
	resolveUndefinedWeakFunctions(moduleRef);
	{
		auto kernel = DynamicLLVM::LLVMGetNamedFunction(moduleRef, _name.c_str());
		if (kernel) {
			prepareCallsForInlining(moduleRef, kernel);
		}
	}
	lowerImageblock();

	// SPIR-V requires structured control flow, while AIR may contain any reducible CFG and keeps local
	// aggregates in memory. Promote locals to SSA values and give every selection and loop its own merge
	// block before translating. The structurizer only handles two-way branches (it replaces a switch
	// terminator with a branch on an undefined condition), and simplifycfg may turn compare chains into
	// switches, so switches are lowered to branches between the two. LLVM has no AIR target, so present the
	// module as the SPIR-V it is being lowered to while the passes run, and restore its triple afterwards.
	// Blocks that end in unreachable are given returns once the helpers are expanded (see returnFromUnreachableBlocks).
	std::string triple = DynamicLLVM::LLVMGetTarget(moduleRef);
	DynamicLLVM::LLVMSetTarget(moduleRef, "spirv64-unknown-unknown");
	auto passOptions = DynamicLLVM::LLVMCreatePassBuilderOptions();
	auto passError = DynamicLLVM::LLVMRunPasses(moduleRef, "always-inline", nullptr, passOptions);
	if (!passError) {
		if (auto entry = DynamicLLVM::LLVMGetNamedFunction(moduleRef, _name.c_str())) {
			returnFromUnreachableBlocks(moduleRef, entry);
			ArrayCopyForwarder(moduleRef, entry).run();
		}
		passError = DynamicLLVM::LLVMRunPasses(moduleRef, "function(sroa,mem2reg,loop-unroll,sroa,mem2reg)", nullptr, passOptions);
	}
	if (!passError) {
		// what is still an array now has an index that is only known at run time
		if (auto entry = DynamicLLVM::LLVMGetNamedFunction(moduleRef, _name.c_str())) {
			ArrayCopyForwarder(moduleRef, entry).split();
		}
		passError = DynamicLLVM::LLVMRunPasses(moduleRef, "function(mem2reg,simplifycfg,lower-switch,structurizecfg)", nullptr, passOptions);
	}
	DynamicLLVM::LLVMDisposePassBuilderOptions(passOptions);
	DynamicLLVM::LLVMSetTarget(moduleRef, triple.c_str());

	if (passError) {
		auto message = DynamicLLVM::LLVMGetErrorMessage(passError);
		std::string detail = message ? message : "unknown LLVM error";
		DynamicLLVM::LLVMDisposeErrorMessage(message);
		throw std::runtime_error("Failed to normalize AIR control flow: " + detail);
	}

	_function = DynamicLLVM::LLVMGetNamedFunction(_module.get(), _name.c_str());

	if (!_function) {
		throw std::runtime_error("Function not found in LLVM module: " + _name);
	}
	keepReinterpretedStorageAsWords(_module.get(), _function, _imageblock.global);
	foldPointerIntegers(_function);

	bindProgramScopeResources();
	// once: it would take the elements its own stores extract for thread_elements()
	lowerSimdgroupMatrixMemory(_module.get(), _function);
	lowerThreadgroupArguments();
	forwardAggregateMembers(_function);
	choosePointerPhis(_module.get(), _function);
	selectAtUses(_module.get(), _function);
	foldUndefinedAddresses(_function);
	foldNullTextures(_function);
};


// TEST
#include <iostream>
#include <cctype>
#include <optional>
#include <string>

#if LLVM_VERSION_MAJOR >= 23
	#define IRIDIUM_IS_BR(opcode) ((opcode) == LLVMUncondBr || (opcode) == LLVMCondBr)
#else
	#define IRIDIUM_IS_BR(opcode) ((opcode) == LLVMBr)
#endif

// Thrown when AIR uses something the translation does not implement. The
// message names the unsupported construct, so a failure identifies itself
// instead of surfacing as a bare "std::exception".
class ImpossibleResultID: public std::exception {
	std::string _message;

public:
	explicit ImpossibleResultID(std::string message):
		_message(std::move(message)) {}

	const char* what() const noexcept override { return _message.c_str(); }
};

// While set, structure and array types are declared without explicit layout, as Private and Function
// memory requires.
static thread_local bool g_layoutFreeTypes = false;

// Objects in these storage classes are single variables of their declared type, not memory at an address: they
// are reached through access chains and cannot be reinterpreted.
static bool isLogicalStorageClass(Iridium::SPIRV::StorageClass storageClass) {
	using Iridium::SPIRV::StorageClass;
	return storageClass == StorageClass::Function || storageClass == StorageClass::Private || storageClass == StorageClass::Workgroup
		|| storageClass == StorageClass::TaskPayloadWorkgroupEXT;
}

class LayoutFreeScope {
public:
	explicit LayoutFreeScope(bool enabled): _previous(g_layoutFreeTypes) { g_layoutFreeTypes = enabled; }
	~LayoutFreeScope() { g_layoutFreeTypes = _previous; }

private:
	bool _previous;
};

// The distance between consecutive objects of a type: its size rounded up to its
// alignment (12-byte float3 objects sit 16 bytes apart).
static size_t allocationSize(const Iridium::SPIRV::Type& type) {
	return (type.size + type.alignment - 1) & ~(type.alignment - 1);
}

static Iridium::SPIRV::ResultID offsetPhysicalPointer(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID basePtr, Iridium::SPIRV::ResultID targetPtrType, uint64_t byteOffset) {
	using namespace Iridium::SPIRV;
	if (byteOffset == 0) {
		if (builder.lookupResultType(basePtr) == targetPtrType) {
			return basePtr;
		}
		auto casted = builder.encodeBitcast(targetPtrType, basePtr);
		builder.setResultType(casted, targetPtrType);
		return casted;
	}
	auto uint64Type = builder.declareType(Type(Type::IntegerTag {}, 64, false));
	auto asInteger = builder.encodeConvertPtrToU(uint64Type, basePtr);
	builder.setResultType(asInteger, uint64Type);
	auto added = builder.encodeArithBinop(Opcode::IAdd, uint64Type, asInteger, builder.declareConstantScalar<uint64_t>(byteOffset));
	builder.setResultType(added, uint64Type);
	auto result = builder.encodeConvertUToPtr(targetPtrType, added);
	builder.setResultType(result, targetPtrType);
	return result;
}

struct MemcpyLeaf {
	std::vector<uint32_t> accessIndices;
	Iridium::SPIRV::ResultID typeID;
	Iridium::SPIRV::Type typeInfo;
	size_t byteOffset;
};

// Whether a leaf can be loaded and stored on its own: 8, 16, 32 and 64-bit integers and floats, alone or in vectors.
// A narrow leaf in device memory is accessed like any narrow load or store through a device pointer is translated:
// as itself, which the device's 8 and 16-bit storage features (all of a device's features are enabled) allow.
static bool isSupportedMemcpyLeafType(Iridium::SPIRV::Builder& builder, const Iridium::SPIRV::Type& info) {
	using Iridium::SPIRV::Type;
	auto scalarOk = [&](const Iridium::SPIRV::Type& scalar) {
		if (scalar.backingType != Type::BackingType::Integer && scalar.backingType != Type::BackingType::FloatingPoint) {
			return false;
		}
		return scalar.scalarWidth == 8 || scalar.scalarWidth == 16 || scalar.scalarWidth == 32 || scalar.scalarWidth == 64;
	};
	if (info.backingType == Type::BackingType::Vector) {
		auto elem = builder.reverseLookupType(info.targetType);
		return elem && scalarOk(*elem);
	}
	return scalarOk(info);
}

static void collectMemcpyLeaves(
	Iridium::SPIRV::Builder& builder,
	Iridium::SPIRV::ResultID typeID,
	size_t baseOffset,
	uint64_t bytes,
	std::vector<uint32_t>& path,
	std::vector<MemcpyLeaf>& leaves,
	bool& boundaryMatch
) {
	using Iridium::SPIRV::Type;
	auto infoOpt = builder.reverseLookupType(typeID);
	if (!infoOpt) {
		throw ImpossibleResultID("llvm.memcpy target has unknown SPIR-V type");
	}
	const auto& info = *infoOpt;
	if (baseOffset + info.size == bytes || baseOffset + allocationSize(info) == bytes) {
		boundaryMatch = true;
	}
	if (info.backingType == Type::BackingType::Structure) {
		for (uint32_t i = 0; i < info.structureMembers.size(); ++i) {
			size_t memberOffset = baseOffset + info.structureMembers[i].offset;
			if (memberOffset >= bytes) {
				if (memberOffset == bytes) {
					boundaryMatch = true;
				}
				break;
			}
			path.push_back(i);
			collectMemcpyLeaves(builder, info.structureMembers[i].id, memberOffset, bytes, path, leaves, boundaryMatch);
			path.pop_back();
		}
		return;
	}
	if (info.backingType == Type::BackingType::Array) {
		auto elemInfo = builder.reverseLookupType(info.targetType);
		if (!elemInfo) {
			throw ImpossibleResultID("llvm.memcpy array element has unknown SPIR-V type");
		}
		size_t stride = allocationSize(*elemInfo);
		for (uint32_t i = 0; i < info.entryCount; ++i) {
			size_t elemOffset = baseOffset + i * stride;
			if (elemOffset >= bytes) {
				if (elemOffset == bytes) {
					boundaryMatch = true;
				}
				break;
			}
			path.push_back(i);
			collectMemcpyLeaves(builder, info.targetType, elemOffset, bytes, path, leaves, boundaryMatch);
			path.pop_back();
		}
		return;
	}
	if (!isSupportedMemcpyLeafType(builder, info)) {
		throw ImpossibleResultID("llvm.memcpy leaf type is unsupported in Vulkan SPIR-V");
	}
	if (baseOffset + info.size > bytes) {
		throw ImpossibleResultID("llvm.memcpy copies a partial leaf");
	}
	leaves.push_back(MemcpyLeaf { path, typeID, info, baseOffset });
}

static Iridium::SPIRV::ResultID accessLogicalLeaf(
	Iridium::SPIRV::Builder& builder,
	Iridium::SPIRV::ResultID basePtr,
	Iridium::SPIRV::StorageClass sc,
	const MemcpyLeaf& leaf
) {
	using namespace Iridium::SPIRV;
	if (leaf.accessIndices.empty()) {
		return basePtr;
	}
	std::vector<ResultID> idxIDs;
	idxIDs.reserve(leaf.accessIndices.size());
	for (uint32_t idx: leaf.accessIndices) {
		idxIDs.push_back(builder.declareConstantScalar<int32_t>(static_cast<int32_t>(idx)));
	}
	auto ptrType = builder.declareType(Type(Type::PointerTag {}, sc, leaf.typeID, 8));
	auto ptr = builder.encodeAccessChain(ptrType, basePtr, std::move(idxIDs));
	builder.setResultType(ptr, ptrType);
	return ptr;
}

static std::vector<MemcpyLeaf> gatherValidatedMemcpyLeaves(
	Iridium::SPIRV::Builder& builder,
	Iridium::SPIRV::ResultID targetTypeID,
	uint64_t bytes
) {
	auto targetInfo = builder.reverseLookupType(targetTypeID);
	if (!targetInfo || bytes > allocationSize(*targetInfo)) {
		throw ImpossibleResultID("Unsupported llvm.memcpy storage class or size");
	}
	std::vector<uint32_t> path;
	std::vector<MemcpyLeaf> leaves;
	bool boundaryMatch = false;
	collectMemcpyLeaves(builder, targetTypeID, 0, bytes, path, leaves, boundaryMatch);
	if (leaves.empty() || !boundaryMatch) {
		throw ImpossibleResultID("Unsupported llvm.memcpy storage class or size");
	}
	return leaves;
}

// Lowers a constant-length llvm.memcpy. `dstAlign` and `srcAlign` are the alignments the call promises for its two
// pointers (their `align` parameter attributes), 0 for a pointer with none. Vulkan wants every access to device
// memory to say how it is aligned, and that may not be less than the size of the largest scalar it reads or writes
// (VUID-StandaloneSpirv-PhysicalStorageBuffer64-06314). So the alignment declared is never more than the pointer's
// promise and the offset of the leaf allow, and a copy that promises less than a leaf needs is refused: a smaller
// access would be a different shape of copy, which is not made. A pointer without the attribute is taken to be
// aligned as the values copied through it need, as a word copy always did. The call's volatile operand is not looked
// at: the loads and stores of this translation do not keep volatile either, and Metal code orders its accesses with
// barriers and atomics, which a copy is not moved across.
static void emitMemcpy(
	Iridium::SPIRV::Builder& builder,
	Iridium::SPIRV::ResultID dstID,
	Iridium::SPIRV::ResultID srcID,
	uint64_t bytes,
	uint64_t dstAlign,
	uint64_t srcAlign
) {
	using namespace Iridium::SPIRV;
	auto dstTypeOpt = builder.reverseLookupType(builder.lookupResultType(dstID));
	auto srcTypeOpt = builder.reverseLookupType(builder.lookupResultType(srcID));
	if (!dstTypeOpt || !srcTypeOpt) {
		throw ImpossibleResultID("llvm.memcpy pointer operand has no recorded type");
	}
	auto dstSC = dstTypeOpt->pointerStorageClass;
	auto srcSC = srcTypeOpt->pointerStorageClass;

	if (dstSC == StorageClass::PhysicalStorageBuffer && srcSC == StorageClass::PhysicalStorageBuffer) {
		if ((bytes % 4) != 0) {
			throw ImpossibleResultID("llvm.memcpy between physical pointers requires a 4-byte multiple length");
		}
		if ((dstAlign != 0 && dstAlign < 4) || (srcAlign != 0 && srcAlign < 4)) {
			throw ImpossibleResultID("llvm.memcpy between physical pointers requires 4-byte aligned pointers");
		}
		auto u32Type = builder.declareType(Type(Type::IntegerTag {}, 32, false));
		auto dPtrType = builder.declareType(Type(Type::PointerTag {}, StorageClass::PhysicalStorageBuffer, u32Type, 8));
		auto sPtrType = builder.declareType(Type(Type::PointerTag {}, StorageClass::PhysicalStorageBuffer, u32Type, 8));
		for (uint64_t idx = 0; idx < bytes / 4; ++idx) {
			auto sPtr = offsetPhysicalPointer(builder, srcID, sPtrType, idx * 4);
			auto dPtr = offsetPhysicalPointer(builder, dstID, dPtrType, idx * 4);
			auto val = builder.encodeLoad(u32Type, sPtr, 4);
			builder.encodeStore(dPtr, val, 4);
		}
		return;
	}

	const bool dstLogical = isLogicalStorageClass(dstSC);
	const bool srcLogical = isLogicalStorageClass(srcSC);
	if ((dstLogical && srcSC == StorageClass::PhysicalStorageBuffer) ||
		(dstSC == StorageClass::PhysicalStorageBuffer && srcLogical))
	{
		const bool psbToLogical = dstLogical;
		ResultID logPtr = psbToLogical ? dstID : srcID;
		ResultID psbPtr = psbToLogical ? srcID : dstID;
		StorageClass logSC = psbToLogical ? dstSC : srcSC;
		ResultID logTargetTypeID = psbToLogical ? dstTypeOpt->targetType : srcTypeOpt->targetType;
		const uint64_t psbAlignAttr = psbToLogical ? srcAlign : dstAlign;
		auto leaves = gatherValidatedMemcpyLeaves(builder, logTargetTypeID, bytes);
		for (const auto& leaf: leaves) {
			size_t elemAlign = (leaf.typeInfo.backingType == Type::BackingType::Vector)
				? builder.reverseLookupType(leaf.typeInfo.targetType)->alignment
				: leaf.typeInfo.alignment;
			// what the address of this leaf is aligned to: the pointer's promise, less if the leaf's offset is
			uint64_t known = psbAlignAttr == 0 ? elemAlign : (leaf.byteOffset ? std::gcd<uint64_t>(psbAlignAttr, leaf.byteOffset) : psbAlignAttr);
			if (known < elemAlign) {
				throw ImpossibleResultID("llvm.memcpy pointer is aligned to less than a physical leaf needs");
			}
			uint8_t psbAlign = static_cast<uint8_t>(std::min<uint64_t>({ elemAlign, known, 64 }));

			ResultID lPtr = accessLogicalLeaf(builder, logPtr, logSC, leaf);
			auto pPtrType = builder.declareType(Type(Type::PointerTag {}, StorageClass::PhysicalStorageBuffer, leaf.typeID, 8));
			auto pPtr = offsetPhysicalPointer(builder, psbPtr, pPtrType, leaf.byteOffset);
			if (psbToLogical) {
				auto val = builder.encodeLoad(leaf.typeID, pPtr, psbAlign);
				builder.encodeStore(lPtr, val, 0);
			} else {
				auto val = builder.encodeLoad(leaf.typeID, lPtr, 0);
				builder.encodeStore(pPtr, val, psbAlign);
			}
		}
		return;
	}

	if (dstLogical && srcLogical) {
		auto dstTargetInfo = builder.reverseLookupType(dstTypeOpt->targetType);
		if (dstTypeOpt->targetType == srcTypeOpt->targetType && dstTargetInfo &&
			(bytes == dstTargetInfo->size || bytes == allocationSize(*dstTargetInfo))) {
			auto val = builder.encodeLoad(dstTypeOpt->targetType, srcID, 0);
			builder.encodeStore(dstID, val, 0);
			return;
		}
		auto dstLeaves = gatherValidatedMemcpyLeaves(builder, dstTypeOpt->targetType, bytes);
		auto srcLeaves = gatherValidatedMemcpyLeaves(builder, srcTypeOpt->targetType, bytes);
		if (dstLeaves.size() != srcLeaves.size()) {
			throw ImpossibleResultID("Unsupported llvm.memcpy storage class or size");
		}
		for (size_t i = 0; i < dstLeaves.size(); ++i) {
			if (dstLeaves[i].typeID != srcLeaves[i].typeID || dstLeaves[i].byteOffset != srcLeaves[i].byteOffset) {
				throw ImpossibleResultID("Unsupported llvm.memcpy storage class or size");
			}
		}
		for (size_t i = 0; i < dstLeaves.size(); ++i) {
			ResultID sPtr = accessLogicalLeaf(builder, srcID, srcSC, srcLeaves[i]);
			ResultID dPtr = accessLogicalLeaf(builder, dstID, dstSC, dstLeaves[i]);
			auto val = builder.encodeLoad(dstLeaves[i].typeID, sPtr, 0);
			builder.encodeStore(dPtr, val, 0);
		}
		return;
	}

	throw ImpossibleResultID("Unsupported llvm.memcpy storage class or size");
}

static Iridium::SPIRV::ResultID integerConstantOfType(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, int64_t value);

// The bits of a scalar or vector of `typeID` whose every byte is `byte` (an 8-bit integer value): the byte widened
// and multiplied by 0x01...01 in an unsigned integer of the scalar's width, reinterpreted as the scalar type.
static Iridium::SPIRV::ResultID repeatedByteValue(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, Iridium::SPIRV::ResultID byte) {
	using namespace Iridium::SPIRV;
	auto info = *builder.reverseLookupType(typeID);
	if (info.backingType == Type::BackingType::Vector) {
		auto element = repeatedByteValue(builder, info.targetType, byte);
		return builder.encodeOp(Opcode::CompositeConstruct, typeID, std::vector<uint32_t>(info.entryCount, element));
	}
	auto width = info.scalarWidth;
	auto unsignedType = builder.declareType(Type(Type::IntegerTag {}, width, false));
	auto byteType = builder.declareType(Type(Type::IntegerTag {}, 8, false));
	auto unsignedByte = builder.lookupResultType(byte) == byteType ? byte : builder.encodeBitcast(byteType, byte);
	ResultID bits = unsignedByte;
	if (width > 8) {
		uint64_t ones = 0;
		for (unsigned i = 0; i < width / 8; ++i) {
			ones = (ones << 8) | 1;
		}
		bits = builder.encodeArithBinop(Opcode::IMul, unsignedType, builder.encodeOp(Opcode::UConvert, unsignedType, { unsignedByte }), integerConstantOfType(builder, unsignedType, static_cast<int64_t>(ones)));
	}
	return unsignedType == typeID ? bits : builder.encodeBitcast(typeID, bits);
}

// Lowers a constant-length llvm.memset: every byte of `bytes` from `dstID` is set to `byte` (an 8-bit value). In
// local and threadgroup memory, whose objects have types, each leaf the range covers is stored whole (the range must
// end on a leaf boundary, as a memcpy's must); a zero fill stores null values. Device memory is written in words when
// the pointer's promise (`dstAlign`, 0 for none) and the length allow it, else byte by byte.
static void emitMemset(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID dstID, Iridium::SPIRV::ResultID byte, bool zero, uint64_t bytes, uint64_t dstAlign) {
	using namespace Iridium::SPIRV;
	auto dstTypeOpt = builder.reverseLookupType(builder.lookupResultType(dstID));
	if (!dstTypeOpt || dstTypeOpt->backingType != Type::BackingType::Pointer) {
		throw ImpossibleResultID("llvm.memset pointer operand has no recorded type");
	}
	auto dstSC = dstTypeOpt->pointerStorageClass;
	if (dstSC == StorageClass::PhysicalStorageBuffer) {
		bool words = bytes % 4 == 0 && (dstAlign == 0 || dstAlign % 4 == 0);
		auto unitType = builder.declareType(Type(Type::IntegerTag {}, words ? 32 : 8, false));
		auto unitPtrType = builder.declareType(Type(Type::PointerTag {}, StorageClass::PhysicalStorageBuffer, unitType, 8));
		auto value = zero ? integerConstantOfType(builder, unitType, 0) : repeatedByteValue(builder, unitType, byte);
		uint64_t unit = words ? 4 : 1;
		for (uint64_t offset = 0; offset < bytes; offset += unit) {
			builder.encodeStore(offsetPhysicalPointer(builder, dstID, unitPtrType, offset), value, static_cast<uint8_t>(unit));
		}
		return;
	}
	if (!isLogicalStorageClass(dstSC)) {
		throw ImpossibleResultID("Unsupported llvm.memset storage class");
	}
	for (const auto& leaf: gatherValidatedMemcpyLeaves(builder, dstTypeOpt->targetType, bytes)) {
		auto pointer = accessLogicalLeaf(builder, dstID, dstSC, leaf);
		auto value = zero ? builder.declareNullValue(leaf.typeID) : repeatedByteValue(builder, leaf.typeID, byte);
		builder.encodeStore(pointer, value, 0);
	}
}

// The type of every pointer into device or constant memory: buffer arguments, getelementptr results and addresses
// loaded from memory. Nothing reads the pointee: a getelementptr computes its byte offset from its own source element
// type, and loads, stores and atomics re-type the pointer to what they access. So a buffer whose element type the
// module doesn't declare (a struct named only in air.arg_type_name) needs no type, and an address loaded from memory
// gets the same type as the argument it may have come from.
static Iridium::SPIRV::ResultID physicalPointerType(Iridium::SPIRV::Builder& builder) {
	using namespace Iridium::SPIRV;
	auto word = builder.declareType(Type(Type::IntegerTag {}, 32, false));
	return builder.declareType(Type(Type::PointerTag {}, StorageClass::PhysicalStorageBuffer, word, 8));
}

// A null device or constant address (`ptr addrspace(1) null`): SPIR-V has no null constant of a physical pointer type,
// so the function converts the integer 0 once, at the start of its entry block, where it dominates every use, also
// the incoming value of a PHI over any edge. Each such null constant the function uses stands for that value until the
// function ends. Called at the start of the entry block, with the function's blocks and the instructions inserted before them.
static void defineNullAddresses(Iridium::SPIRV::Builder& builder, const std::vector<LLVMBasicBlockRef>& blocks, const std::vector<LLVMValueRef>& extraInstructions) {
	using namespace Iridium::SPIRV;
	std::vector<LLVMValueRef> nulls;
	auto scan = [&](LLVMValueRef inst) {
		auto count = DynamicLLVM::LLVMGetNumOperands(inst);
		for (int i = 0; i < count; ++i) {
			auto operand = DynamicLLVM::LLVMGetOperand(inst, i);
			if (!operand || DynamicLLVM::LLVMGetValueKind(operand) != LLVMConstantPointerNullValueKind) {
				continue;
			}
			auto addressSpace = DynamicLLVM::LLVMGetPointerAddressSpace(DynamicLLVM::LLVMTypeOf(operand));
			if ((addressSpace == 1 || addressSpace == 2) && std::find(nulls.begin(), nulls.end(), operand) == nulls.end()) {
				nulls.push_back(operand);
			}
		}
	};
	for (auto inst: extraInstructions) {
		scan(inst);
	}
	for (auto block: blocks) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			scan(inst);
		}
	}
	if (nulls.empty()) {
		return;
	}
	auto type = physicalPointerType(builder);
	auto null = builder.encodeConvertUToPtr(type, builder.declareConstantScalar<uint64_t>(0));
	builder.setResultType(null, type);
	for (auto value: nulls) {
		builder.associateFunctionResultID(null, reinterpret_cast<uintptr_t>(value));
	}
}

// Vulkan requires an access through a physical pointer to be aligned to the largest scalar it reads or writes, which
// for an address is all of its 8 bytes. A smaller alignment in the module is refused rather than assumed to be wrong;
// a larger one is reported as 8.
static unsigned addressAlignment(unsigned alignment) {
	if (alignment < 8) {
		throw ImpossibleResultID("device memory access of an address with alignment " + std::to_string(alignment) + "; addresses need 8");
	}
	return 8;
}

// Whether a 64-bit number at an address of `alignment` bytes has to be moved as two 32-bit words: SPIR-V wants an
// access through a physical address aligned to the largest scalar in it, and AIR can be aligned to 4 only.
static bool accessedAsWords(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID type, unsigned alignment) {
	using namespace Iridium::SPIRV;
	auto info = builder.reverseLookupType(type);
	return alignment == 4 && info && info->scalarWidth == 64
		&& (info->backingType == Type::BackingType::Integer || info->backingType == Type::BackingType::FloatingPoint);
}

// `physical` is set for a type laid out in device or constant memory, where a device or constant pointer is an address
// and becomes a physicalPointerType. Elsewhere a bare pointer type can't be lowered: it could name a variable, a
// texture or a sampler (textures are addrspace(1) and samplers addrspace(2) as well).
static Iridium::SPIRV::ResultID llvmTypeToSPIRVType(Iridium::SPIRV::Builder& builder, LLVMTypeRef llvmType, bool physical = false) {
	using namespace Iridium::SPIRV;

	auto kind = DynamicLLVM::LLVMGetTypeKind(llvmType);

	switch (kind) {
		case LLVMVoidTypeKind:
			return builder.declareType(Type(Type::VoidTag {}));

		case LLVMHalfTypeKind:
			return builder.declareType(Type(Type::FloatTag {}, 16));

		case LLVMFloatTypeKind:
			return builder.declareType(Type(Type::FloatTag {}, 32));

		case LLVMDoubleTypeKind:
			return builder.declareType(Type(Type::FloatTag {}, 64));

		case LLVMX86_FP80TypeKind:
			return builder.declareType(Type(Type::FloatTag {}, 80));

		case LLVMFP128TypeKind:
			return builder.declareType(Type(Type::FloatTag {}, 128));

		case LLVMIntegerTypeKind:
			if (DynamicLLVM::LLVMGetIntTypeWidth(llvmType) == 1) {
				return builder.declareType(Type(Type::BooleanTag {}));
			}
			return builder.declareType(Type(Type::IntegerTag {}, DynamicLLVM::LLVMGetIntTypeWidth(llvmType), /* TODO: how to determine this? */ true));

		case LLVMFunctionTypeKind: {
			auto retType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetReturnType(llvmType));
			std::vector<ResultID> paramTypes;
			std::vector<LLVMTypeRef> llvmParamTypes(DynamicLLVM::LLVMCountParamTypes(llvmType));
			DynamicLLVM::LLVMGetParamTypes(llvmType, llvmParamTypes.data());
			for (auto& typeRef: llvmParamTypes) {
				paramTypes.push_back(llvmTypeToSPIRVType(builder, typeRef));
			}
			return builder.declareType(Type(Type::FunctionTag {}, retType, paramTypes, 8));
		} break;

		case LLVMStructTypeKind: {
			std::vector<Type::Member> members;
			auto len = DynamicLLVM::LLVMCountStructElementTypes(llvmType);
			// unfortunately, LLVM's C API provides no way to determine the offset of a structure member.
			// nor does it provide a way to determine the size or alignment of a type as a constant expression.
			// therefore, we'll need to calculate these values ourselves.
			auto structAlignment = 1;
			if (!DynamicLLVM::LLVMIsPackedStruct(llvmType)) {
				// see which member has the greatest alignment
				for (size_t i = 0; i < len; ++i) {
					auto typeAtIndex = DynamicLLVM::LLVMStructGetTypeAtIndex(llvmType, i);
					auto type = llvmTypeToSPIRVType(builder, typeAtIndex, physical);
					auto typeInst = *builder.reverseLookupType(type);
					if (typeInst.alignment > structAlignment) {
						structAlignment = typeInst.alignment;
					}
				}

				// round the alignment up to a vec4 alignment multiple
				// (commented-out because this is wrong when using std430)
				//structAlignment = (structAlignment + 15) & ~15;
			}
			size_t offset = 0;
			for (size_t i = 0; i < len; ++i) {
				auto typeAtIndex = DynamicLLVM::LLVMStructGetTypeAtIndex(llvmType, i);
				auto type = llvmTypeToSPIRVType(builder, typeAtIndex, physical);
				auto typeInst = *builder.reverseLookupType(type);
				auto alignmentToUse = (typeInst.alignment < structAlignment) ? typeInst.alignment : structAlignment;
				// align the offset
				offset = (offset + (alignmentToUse - 1)) & ~(alignmentToUse - 1);
				members.push_back(Type::Member { type, offset, {} });
				// increment the offset
				offset += allocationSize(typeInst);
			}
			// align the final offset to determine the structure size
			offset = (offset + (structAlignment - 1)) & ~(structAlignment - 1);
			Type structType(Type::StructureTag {}, members, offset, structAlignment);
			structType.layoutFree = g_layoutFreeTypes;
			return builder.declareType(structType);
		} break;

		case LLVMPointerTypeKind: {
			auto addrSpace = DynamicLLVM::LLVMGetPointerAddressSpace(llvmType);
			if (physical && (addrSpace == 1 || addrSpace == 2)) {
				return physicalPointerType(builder);
			}
			throw ImpossibleResultID("cannot resolve pointee of opaque pointer (addrspace "
				+ std::to_string((unsigned)addrSpace) + "); derive it from AIR argument metadata");
		} break;

		case LLVMVectorTypeKind: {
			auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetElementType(llvmType));
			// SPIR-V vectors have at least two components: a one-component vector is its element (see isOneComponentVector)
			if (DynamicLLVM::LLVMGetVectorSize(llvmType) == 1) {
				return type;
			}
			// an 8x8 simdgroup matrix (see lowerSimdgroupMatrixMemory) is an array of its elements, which only
			// functions hold
			if (DynamicLLVM::LLVMGetVectorSize(llvmType) == 64) {
				auto typeInst = *builder.reverseLookupType(type);
				Type arrayType(Type::ArrayTag {}, type, 64, typeInst.size * 64, typeInst.alignment);
				arrayType.layoutFree = true;
				return builder.declareType(arrayType);
			}
			return builder.declareType(Type(Type::VectorTag {}, DynamicLLVM::LLVMGetVectorSize(llvmType), type));
		} break;

		case LLVMArrayTypeKind: {
			auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetElementType(llvmType), physical);
			auto typeInst = *builder.reverseLookupType(type);
			auto elmCount = DynamicLLVM::LLVMGetArrayLength(llvmType);
			size_t stride = (typeInst.size + typeInst.alignment - 1) & ~(typeInst.alignment - 1);
			Type arrayType(Type::ArrayTag {}, type, elmCount, stride * elmCount, typeInst.alignment);
			arrayType.layoutFree = g_layoutFreeTypes;
			return builder.declareType(arrayType);
		} break;

		default:
			throw ImpossibleResultID("unhandled LLVM type kind " + std::to_string((int)kind));
	}
};

static std::string_view llvmMDStringToStringView(LLVMValueRef llvmMDString) {
	unsigned int length = 0;
	auto rawStr = DynamicLLVM::LLVMGetMDString(llvmMDString, &length);
	return std::string_view(rawStr, length);
};

// The operands of an AIR argument descriptor: index, kind, then the kind's own entries. A parameter that
// is only present when a function constant holds is described with the wrapper `air.function_constant,
// <predicate>` between the index and the kind; the argument is still declared, so it is described as
// the argument it would be.
static std::vector<LLVMValueRef> airParameterOperands(LLVMValueRef parameterOperand) {
	std::vector<LLVMValueRef> info(DynamicLLVM::LLVMGetMDNodeNumOperands(parameterOperand));
	DynamicLLVM::LLVMGetMDNodeOperands(parameterOperand, info.data());
	if (info.size() >= 4 && info[1] && DynamicLLVM::LLVMIsAMDString(info[1]) && llvmMDStringToStringView(info[1]) == "air.function_constant") {
		info.erase(info.begin() + 1, info.begin() + 3);
	}
	return info;
}

// The kind of a parameter (air.buffer, air.texture, ...): the second operand of its description, which a malformed
// module may not have.
static std::string_view airParameterKind(const std::vector<LLVMValueRef>& parameterInfo) {
	if (parameterInfo.size() < 2 || !parameterInfo[1] || !DynamicLLVM::LLVMIsAMDString(parameterInfo[1])) {
		throw ImpossibleResultID("a parameter description has no kind");
	}
	return llvmMDStringToStringView(parameterInfo[1]);
}

// The integer operand at `index` of a parameter description, which a malformed module may not have.
static int64_t airParameterInteger(const std::vector<LLVMValueRef>& parameterInfo, size_t index) {
	if (index >= parameterInfo.size() || !parameterInfo[index] || !DynamicLLVM::LLVMIsAConstantInt(parameterInfo[index])) {
		throw ImpossibleResultID("a parameter description has a missing or non-integer operand");
	}
	return DynamicLLVM::LLVMConstIntGetSExtValue(parameterInfo[index]);
}

// The string operand at `index` of a parameter description, which a malformed module may not have.
static std::string_view airParameterString(const std::vector<LLVMValueRef>& parameterInfo, size_t index) {
	if (index >= parameterInfo.size() || !parameterInfo[index] || !DynamicLLVM::LLVMIsAMDString(parameterInfo[index])) {
		throw ImpossibleResultID("a parameter description has a missing or non-string operand");
	}
	return llvmMDStringToStringView(parameterInfo[index]);
}

// Returns the operand that follows the given MDString key in an AIR argument
// descriptor, or nullptr if the key is absent.
static LLVMValueRef findAIMDValue(LLVMValueRef mdNode, std::string_view key) {
	unsigned int count = DynamicLLVM::LLVMGetMDNodeNumOperands(mdNode);
	std::vector<LLVMValueRef> operands(count);
	DynamicLLVM::LLVMGetMDNodeOperands(mdNode, operands.data());

	for (unsigned int i = 0; i + 1 < count; i++) {
		unsigned int length = 0;
		if (!DynamicLLVM::LLVMGetMDString(operands[i], &length)) {
			continue;
		}
		if (llvmMDStringToStringView(operands[i]) == key) {
			return operands[i + 1];
		}
	}

	return nullptr;
}

// Whether an AIR argument descriptor carries the given flag (an MDString with no value, such as air.flat).
static bool hasAIMDFlag(LLVMValueRef mdNode, std::string_view key) {
	unsigned int count = DynamicLLVM::LLVMGetMDNodeNumOperands(mdNode);
	std::vector<LLVMValueRef> operands(count);
	DynamicLLVM::LLVMGetMDNodeOperands(mdNode, operands.data());

	for (unsigned int i = 0; i < count; i++) {
		unsigned int length = 0;
		if (DynamicLLVM::LLVMGetMDString(operands[i], &length) && llvmMDStringToStringView(operands[i]) == key) {
			return true;
		}
	}

	return false;
}

// Splits a Metal type name into its scalar base name and component count.
// Metal spells vectors by suffixing the scalar with a count ("float4", "uint2")
// and marks the padded vector layouts with a "packed_" prefix, which does not
// change the element type.
static bool splitMetalTypeName(std::string_view name, std::string_view& base, size_t& count, size_t* rows = nullptr) {
	count = 1;
	if (rows) *rows = 1;
	constexpr std::string_view packedPrefix = "packed_";
	bool packed = name.substr(0, packedPrefix.size()) == packedPrefix;
	if (packed) name.remove_prefix(packedPrefix.size());
	auto digits = name.find_first_of("0123456789");
	if (digits == std::string_view::npos) { base = name; return true; }
	base = name.substr(0, digits);
	auto dimensions = name.substr(digits);
	auto dimension = [](char c) { return c >= '2' && c <= '4'; };
	if (dimensions.size() == 1 && dimension(dimensions[0])) {
		count = dimensions[0] - '0';
		return true;
	}
	if (!packed && dimensions.size() == 3 && dimension(dimensions[0]) &&
		dimensions[1] == 'x' && dimension(dimensions[2])) {
		count = dimensions[0] - '0';
		if (rows) *rows = dimensions[2] - '0';
		return true;
	}
	count = 0;
	return false;
}

// Returns std::nullopt for a name that is not a Metal scalar, so callers can
// fall back to resolving it as a named module type.
//
// Integer signedness is deliberately not taken from the Metal name. LLVM IR
// integers carry no signedness, so a type derived from IR (a getelementptr's
// source element type, say) is always signed here. Deriving unsigned types
// from air.arg_type_name would make the two paths disagree: spirv-val rejects
// the mismatch because OpTypeInt 32 0 and OpTypeInt 32 1 are distinct types
// even though the bytes are identical. Metal only gives unsignedness meaning
// at arithmetic sites, so storage and access-chain types are uniformly signed
// to keep one type per layout.
static std::optional<Iridium::SPIRV::Type> spirvScalarTypeForMetalBase(std::string_view base) {
	using Iridium::SPIRV::Type;

	if (base == "float") { return Type(Type::FloatTag {}, 32); }
	if (base == "half") { return Type(Type::FloatTag {}, 16); }
	if (base == "double") { return Type(Type::FloatTag {}, 64); }

	if (base == "int" || base == "uint") { return Type(Type::IntegerTag {}, 32, true); }
	if (base == "short" || base == "ushort") { return Type(Type::IntegerTag {}, 16, true); }
	if (base == "long" || base == "ulong") { return Type(Type::IntegerTag {}, 64, true); }
	if (base == "char" || base == "bool") { return Type(Type::IntegerTag {}, 8, true); }


	if (base == "uchar") { return Type(Type::IntegerTag {}, 8, true); }

	return std::nullopt;
}

// air.convert.f.<to>.f.<from> converts between floating-point types of different widths,
// where each type is a scalar (f16, f32) or a vector of them (v4f16, ...). MSL has no double
// type, so f64 names are rejected rather than lowered to Float64 code.
static bool isFloatWidthConversion(std::string_view name) {
	constexpr std::string_view prefix = "air.convert.";
	if (name.substr(0, prefix.size()) != prefix) {
		return false;
	}

	std::string_view parts[4];
	size_t count = 0;
	std::string_view rest = name.substr(prefix.size());
	while (true) {
		if (count == 4) {
			return false;
		}
		auto dot = rest.find('.');
		parts[count++] = rest.substr(0, dot);
		if (dot == std::string_view::npos) {
			break;
		}
		rest.remove_prefix(dot + 1);
	}

	// Metal vector types have 2, 3 or 4 components (MSL specification, vector data types).
	auto element = [](std::string_view type, std::string_view& scalar, std::string_view& vector) {
		vector = {};
		if (!type.empty() && type[0] == 'v') {
			if (type.size() < 2 || type[1] < '2' || type[1] > '4') {
				return false;
			}
			vector = type.substr(0, 2);
			type.remove_prefix(2);
		}
		scalar = type;
		return scalar == "f16" || scalar == "f32";
	};

	std::string_view toScalar, toVector, fromScalar, fromVector;
	return count == 4 && parts[0] == "f" && parts[2] == "f"
		&& element(parts[1], toScalar, toVector) && element(parts[3], fromScalar, fromVector)
		&& toVector == fromVector && toScalar != fromScalar;
}

// An argument's air.arg_type_name is a scalar, a vector, or the name of a
// struct declared in the module ("Uniforms", "AAPLVertex"). Struct names are
// resolved against the module, since the opaque pointer parameter no longer
// carries the type. LLVM prefixes named struct types with "struct.".
static Iridium::SPIRV::ResultID spirvTypeForAIRTypeName(Iridium::SPIRV::Builder& builder, LLVMModuleRef module, std::string_view name) {
	using Iridium::SPIRV::Type;

	std::string_view base;
	size_t count = 0, rows = 1;
	bool valid = splitMetalTypeName(name, base, count, &rows);

	if (auto scalar = spirvScalarTypeForMetalBase(base)) {
		if (!valid) throw std::runtime_error("Invalid Metal type dimensions: " + std::string(name));
		if (rows > 1 && base != "float" && base != "half")
			throw std::runtime_error("Unsupported Metal matrix element type: " + std::string(name));
		auto scalarID = builder.declareType(*scalar);

		if (count == 1 && rows == 1) {
			return scalarID;
		}

		if (rows > 1) {
			auto column = builder.declareType(Type(Type::VectorTag {}, rows, scalarID));
			auto columnInst = *builder.reverseLookupType(column);
			return builder.declareType(Type(Type::ArrayTag {}, column, count, allocationSize(columnInst) * count, columnInst.alignment));
		}
		// packed_T names the same vector as T
		return builder.declareType(Type(Type::VectorTag {}, count, scalarID));
	}

	std::string owned(name);
	auto named = DynamicLLVM::LLVMGetTypeByName(module, owned.c_str());
	if (!named) {
		named = DynamicLLVM::LLVMGetTypeByName(module, ("struct." + owned).c_str());
	}
	if (!named) {
		named = DynamicLLVM::LLVMGetTypeByName(module, ("class." + owned).c_str());
	}
	if (named) {
		return llvmTypeToSPIRVType(builder, named);
	}

	return builder.declareType(Type(Type::IntegerTag {}, 8, false));
}

static Iridium::SPIRV::ResultID llvmGEPToResultID(Iridium::SPIRV::Builder& builder, LLVMValueRef inst);

// The interface location of a vertex output, fragment input or fragment output, from its AIR descriptor.
// [[user(locnN)]] varyings name their location explicitly (it is what links the two stages), and a
// fragment output carries its color attachment index after air.render_target. Anything else keeps the
// position-based `fallback`.
static uint32_t airInterfaceLocation(LLVMValueRef descriptor, uint32_t fallback) {
	std::vector<LLVMValueRef> operands(DynamicLLVM::LLVMGetMDNodeNumOperands(descriptor));
	DynamicLLVM::LLVMGetMDNodeOperands(descriptor, operands.data());

	for (size_t i = 0; i < operands.size(); ++i) {
		if (!operands[i] || !DynamicLLVM::LLVMIsAMDString(operands[i])) {
			continue;
		}
		auto value = llvmMDStringToStringView(operands[i]);

		constexpr std::string_view userPrefix = "user(locn";
		if (value.size() > userPrefix.size() + 1 && value.substr(0, userPrefix.size()) == userPrefix && value.back() == ')') {
			auto digits = value.substr(userPrefix.size(), value.size() - userPrefix.size() - 1);
			uint32_t location = 0;
			for (char digit: digits) {
				if (digit < '0' || digit > '9') {
					throw ImpossibleResultID("invalid varying location " + std::string(value));
				}
				location = location * 10 + (digit - '0');
			}
			return location;
		}

		if (value == "air.render_target" && i + 1 < operands.size() && DynamicLLVM::LLVMIsAConstantInt(operands[i + 1])) {
			return DynamicLLVM::LLVMConstIntGetZExtValue(operands[i + 1]);
		}
	}

	return fallback;
}

// The name and type of a varying that Metal pairs by them, from its AIR descriptor: one whose key is
// `generated(<length><name><type>)`, which is what Metal's compiler gives a member with no [[user(...)]], with the
// member's name and its type as the Itanium ABI mangles it (`generated(8texcoordDv2_f)` for `float2 texcoord`). That
// is the type itself, while air.arg_type_name is only how the source spelled it.
// Returns false for every other descriptor: one with user(...), with a key of another form or without air.arg_name.
static bool airGeneratedVarying(LLVMValueRef descriptor, std::string& name, std::string& type) {
	std::vector<LLVMValueRef> operands(DynamicLLVM::LLVMGetMDNodeNumOperands(descriptor));
	DynamicLLVM::LLVMGetMDNodeOperands(descriptor, operands.data());
	constexpr std::string_view prefix = "generated(";
	std::string_view generated;
	for (size_t i = 0; i < operands.size(); ++i) {
		if (!operands[i] || !DynamicLLVM::LLVMIsAMDString(operands[i])) {
			continue;
		}
		auto key = llvmMDStringToStringView(operands[i]);
		if (key.substr(0, 5) == "user(") {
			return false;
		}
		if (key.size() > prefix.size() && key.substr(0, prefix.size()) == prefix && key.back() == ')') {
			generated = key.substr(prefix.size(), key.size() - prefix.size() - 1);
		}
		if (key == "air.arg_name" && i + 1 < operands.size() && DynamicLLVM::LLVMIsAMDString(operands[i + 1])) {
			name = std::string(llvmMDStringToStringView(operands[i + 1]));
		}
	}
	auto length = std::to_string(name.size());
	if (name.empty() || generated.substr(0, length.size()) != length || generated.substr(length.size(), name.size()) != name) {
		return false;
	}
	type = std::string(generated.substr(length.size() + name.size()));
	return !type.empty();
}

static Iridium::SPIRV::ResultID llvmValueToResultID(Iridium::SPIRV::Builder& builder, LLVMValueRef llvmValue) {
	using namespace Iridium::SPIRV;

	auto kind = DynamicLLVM::LLVMGetValueKind(llvmValue);
	auto type = DynamicLLVM::LLVMTypeOf(llvmValue);
	auto typeKind = DynamicLLVM::LLVMGetTypeKind(type);

	{
		ResultID maybe = builder.lookupResultID(reinterpret_cast<uintptr_t>(llvmValue));
		if (maybe != ResultIDInvalid) {
			if (kind == LLVMGlobalVariableValueKind) {
				// every function using a global variable lists it in its entry point interface
				builder.referenceGlobalVariable(maybe);
			}
			return maybe;
		}
	}

	// LLVM 23 represents a floating-point vector splat (e.g. `<3 x float> zeroinitializer`) as a vector-typed
	// ConstantFP rather than ConstantAggregateZero/ConstantDataVector. Declare the scalar and splat it into a composite.
	if (kind == LLVMConstantFPValueKind && typeKind == LLVMVectorTypeKind) {
		auto elementKind = DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMGetElementType(type));
		LLVMBool losesInfo = false;
		auto val = DynamicLLVM::LLVMConstRealGetDouble(llvmValue, &losesInfo);
		ResultID element = ResultIDInvalid;
		switch (elementKind) {
			case LLVMFloatTypeKind: element = builder.declareConstantScalar<float>(val); break;
			case LLVMDoubleTypeKind: element = builder.declareConstantScalar<double>(val); break;
			case LLVMHalfTypeKind: {
				Iridium::Float16 tmp = val;
				element = builder.declareConstantScalar<const Iridium::Float16*>(&tmp);
			} break;
			default:
				throw ImpossibleResultID("unsupported float vector constant element type kind " + std::to_string((int)elementKind));
		}
		if (DynamicLLVM::LLVMGetVectorSize(type) == 1) {
			return element;
		}
		std::vector<ResultID> vals(DynamicLLVM::LLVMGetVectorSize(type), element);
		return builder.declareConstantComposite(llvmTypeToSPIRVType(builder, type), vals);
	}

	switch (kind) {
		case LLVMGlobalVariableValueKind: {
			// a threadgroup variable (address space 3), shared by the threads of a threadgroup
			if (DynamicLLVM::LLVMGetPointerAddressSpace(type) == 3) {
				LayoutFreeScope layoutFree(true);
				auto valueType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGlobalGetValueType(llvmValue));
				auto pointerType = builder.declareType(Type(Type::PointerTag {}, StorageClass::Workgroup, valueType, 8));
				auto result = builder.addGlobalVariable(pointerType, StorageClass::Workgroup);
				builder.setResultType(result, pointerType);
				builder.associateExistingResultID(result, reinterpret_cast<uintptr_t>(llvmValue));
				builder.referenceGlobalVariable(result);
				return result;
			}

			// a constant the function keeps in memory, such as a lookup table
			auto initializer = DynamicLLVM::LLVMGetInitializer(llvmValue);
			if (!initializer) {
				throw ImpossibleResultID("global variable without an initializer");
			}
			LayoutFreeScope layoutFree(true);
			auto valueType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGlobalGetValueType(llvmValue));
			auto pointerType = builder.declareType(Type(Type::PointerTag {}, StorageClass::Private, valueType, 8));
			// an undefined initial value leaves the variable uninitialized: OpUndef is not a constant instruction,
			// so it cannot be a variable's initializer
			auto initializerKind = DynamicLLVM::LLVMGetValueKind(initializer);
			bool undefinedInitializer = initializerKind == LLVMUndefValueValueKind || initializerKind == LLVMPoisonValueValueKind;
			auto initialValue = undefinedInitializer ? ResultIDInvalid : llvmValueToResultID(builder, initializer);
			auto result = builder.addGlobalVariable(pointerType, StorageClass::Private, initialValue);
			builder.setResultType(result, pointerType);
			builder.associateExistingResultID(result, reinterpret_cast<uintptr_t>(llvmValue));
			builder.referenceGlobalVariable(result);
			return result;
		} break;

		case LLVMConstantIntValueKind: {
			auto width = DynamicLLVM::LLVMGetIntTypeWidth(type);
			if (width != 1 && width != 8 && width != 16 && width != 32 && width != 64) {
				throw ImpossibleResultID("unsupported integer constant width " + std::to_string(width));
			}
			auto val = DynamicLLVM::LLVMConstIntGetSExtValue(llvmValue);
			switch (width) {
				case 1: return builder.declareConstantScalar<bool>(val != 0);
				case 8: return builder.declareConstantScalar<int8_t>(val);
				case 16: return builder.declareConstantScalar<int16_t>(val);
				case 32: return builder.declareConstantScalar<int32_t>(val);
				case 64: return builder.declareConstantScalar<int64_t>(val);
			}
			throw ImpossibleResultID("unreachable integer constant width");
		} break;

		case LLVMConstantFPValueKind: {
			LLVMBool losesInfo = false;
			auto val = DynamicLLVM::LLVMConstRealGetDouble(llvmValue, &losesInfo);

			switch (typeKind) {
				case LLVMFloatTypeKind:
					return builder.declareConstantScalar<float>(val);

				case LLVMDoubleTypeKind:
					return builder.declareConstantScalar<double>(val);

				case LLVMHalfTypeKind: {
					Iridium::Float16 tmp = val;
					return builder.declareConstantScalar<const Iridium::Float16*>(&tmp);
				} break;

				default:
					throw ImpossibleResultID("unsupported float constant type kind " + std::to_string((int)typeKind));
			}
		} break;

		case LLVMConstantStructValueKind:
		case LLVMConstantArrayValueKind:
		case LLVMConstantVectorValueKind: {
			std::vector<ResultID> vals;
			auto count = typeKind == LLVMStructTypeKind ? DynamicLLVM::LLVMCountStructElementTypes(type)
				: (typeKind == LLVMArrayTypeKind ? DynamicLLVM::LLVMGetArrayLength(type) : DynamicLLVM::LLVMGetVectorSize(type));

			for (size_t i = 0; i < count; ++i) {
				auto constant = DynamicLLVM::LLVMGetOperand(llvmValue, i);
				vals.push_back(llvmValueToResultID(builder, constant));
			}

			if (typeKind == LLVMVectorTypeKind && count == 1) {
				return vals[0];
			}
			return builder.declareConstantComposite(llvmTypeToSPIRVType(builder, type), vals);
		} break;

		case LLVMConstantDataArrayValueKind:
		case LLVMConstantDataVectorValueKind: {
			std::vector<ResultID> vals;

			auto count = typeKind == LLVMArrayTypeKind ? DynamicLLVM::LLVMGetArrayLength(type) : DynamicLLVM::LLVMGetVectorSize(type);

			for (size_t i = 0; i < count; ++i) {
				auto constant = DynamicLLVM::LLVMGetElementAsConstant(llvmValue, i);
				vals.push_back(llvmValueToResultID(builder, constant));
			}

			if (typeKind == LLVMVectorTypeKind && count == 1) {
				return vals[0];
			}
			return builder.declareConstantComposite(llvmTypeToSPIRVType(builder, type), vals);
		} break;

		case LLVMPoisonValueValueKind:
		case LLVMUndefValueValueKind: {
			return builder.declareUndefinedValue(llvmTypeToSPIRVType(builder, type));
		} break;

		case LLVMConstantPointerNullValueKind: {
			// a null device or constant address is defined by the function that uses it (see defineNullAddresses)
			throw ImpossibleResultID("null pointer in address space " + std::to_string(DynamicLLVM::LLVMGetPointerAddressSpace(type))
				+ (DynamicLLVM::LLVMGetPointerAddressSpace(type) == 1 || DynamicLLVM::LLVMGetPointerAddressSpace(type) == 2 ? " used outside an instruction" : ""));
		} break;

		case LLVMConstantAggregateZeroValueKind: {
			// SPIR-V's concept of 'null' seems to map pretty cleanly to LLVM's zero-initializers
			return builder.declareNullValue(llvmTypeToSPIRVType(builder, type));
		} break;

		case LLVMConstantExprValueKind: {
			switch (DynamicLLVM::LLVMGetConstOpcode(llvmValue)) {
				case LLVMGetElementPtr: {
					auto base = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(llvmValue, 0));
					auto pointer = builder.reverseLookupType(builder.lookupResultType(base));
					if (!pointer || pointer->backingType != Type::BackingType::Pointer ||
						(pointer->pointerStorageClass != StorageClass::PhysicalStorageBuffer && !isLogicalStorageClass(pointer->pointerStorageClass)))
					{
						throw ImpossibleResultID("constant getelementptr requires a known physical buffer pointer or a global variable");
					}
					return llvmGEPToResultID(builder, llvmValue);
				} break;

				case LLVMBitCast: {
					auto target = DynamicLLVM::LLVMGetOperand(llvmValue, 0);
					auto targetID = llvmValueToResultID(builder, target);
					auto targetType = builder.lookupResultType(targetID);
					auto targetTypeInst = *builder.reverseLookupType(targetType);

#if 1
					if (targetTypeInst.backingType == Type::BackingType::Pointer) {
						auto targetElmTypeInst = *builder.reverseLookupType(targetTypeInst.targetType);

						if (targetElmTypeInst.backingType == Type::BackingType::Sampler) {
							// HACK: don't bitcast sampler pointers. while this should be perfectly legal SPIR-V (and should be allowed in the Vulkan environment),
							//       some vendors (e.g. AMD) don't handle this properly and it can cause segfaults. we don't really need to do anything weird with it anyways
							//       (i'm 95% sure Metal bitcode doesn't do any pointer shenanigans with samplers), so just keep the original pointer.
							return targetID;
						}
					}
#endif

					return builder.encodeBitcast(llvmTypeToSPIRVType(builder, type), targetID);
				} break;

				default:
					throw ImpossibleResultID("unsupported LLVM value kind " + std::to_string((int)kind));
			}
		} break;

		case LLVMInstructionValueKind:
			// an instruction that no case of the function translation gave a result: its value is used where it cannot be
			throw ImpossibleResultID("the result of an LLVM instruction with opcode " + std::to_string((int)DynamicLLVM::LLVMGetInstructionOpcode(llvmValue)) + " is used in a way that is not supported");

		default:
			throw ImpossibleResultID("unsupported LLVM value kind " + std::to_string((int)kind));
	}
};

// Whether `type` is a vector of one component, which is translated as its element: SPIR-V has no such vectors.
static bool isOneComponentVector(LLVMTypeRef type) {
	return DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind && DynamicLLVM::LLVMGetVectorSize(type) == 1;
}

static bool isThreeLaneVector(LLVMTypeRef type) {
	return DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind && DynamicLLVM::LLVMGetVectorSize(type) == 3;
}

// The first 3-lane vector in a type, looking through array elements and struct members.
static LLVMTypeRef threeLaneVectorIn(LLVMTypeRef type) {
	if (isThreeLaneVector(type)) {
		return type;
	}
	switch (DynamicLLVM::LLVMGetTypeKind(type)) {
		case LLVMArrayTypeKind:
			return threeLaneVectorIn(DynamicLLVM::LLVMGetElementType(type));
		case LLVMStructTypeKind:
			for (unsigned i = 0; i < DynamicLLVM::LLVMCountStructElementTypes(type); ++i) {
				if (auto vector = threeLaneVectorIn(DynamicLLVM::LLVMStructGetTypeAtIndex(type, i))) {
					return vector;
				}
			}
			return nullptr;
		default:
			return nullptr;
	}
}

// Local variables and program-scope constants whose storage is reached in ways their type cannot express: a union of a
// vector and an array of bytes, a pointer to a variable cast to a pointer to smaller elements, with an index that is only
// known at run time, or a table that the compiler gave the type of a structure (it does for one that is partly filled)
// and that is indexed as the array it is. LLVM addresses memory as bytes, but these objects have no address in SPIR-V:
// only the members and elements of their own type can be selected. Such an object is declared as an array of 32-bit words
// instead, and each load and store of it becomes loads and stores of the words that hold the bytes, in the
// little-endian order that Metal's memory has. Only an object that needs it is changed, and only if all uses of it are
// loads and stores of numbers.
class StorageAsWords {
public:
	explicit StorageAsWords(LLVMModuleRef module):
		_module(module),
		_context(DynamicLLVM::LLVMGetModuleContext(module)),
		_layout(DynamicLLVM::LLVMGetModuleDataLayout(module)),
		_int32(DynamicLLVM::LLVMInt32TypeInContext(_context)),
		_int64(DynamicLLVM::LLVMInt64TypeInContext(_context)) {}

	void run(LLVMValueRef function) {
		std::vector<LLVMValueRef> variables;
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
				if (isAlloca(inst)) {
					variables.push_back(inst);
				}
			}
		}
		_builder = DynamicLLVM::LLVMCreateBuilderInContext(_context);
		for (auto variable: variables) {
			auto count = DynamicLLVM::LLVMGetOperand(variable, 0);
			if (!DynamicLLVM::LLVMIsAConstantInt(count) || DynamicLLVM::LLVMConstIntGetZExtValue(count) != 1) {
				continue;
			}
			if (needsWords(variable, DynamicLLVM::LLVMGetAllocatedType(variable)) && canConvert(variable)) {
				convert(variable);
			}
		}
		std::vector<LLVMValueRef> constants;
		for (auto global = DynamicLLVM::LLVMGetFirstGlobal(_module); global; global = DynamicLLVM::LLVMGetNextGlobal(global)) {
			if (DynamicLLVM::LLVMGetPointerAddressSpace(DynamicLLVM::LLVMTypeOf(global)) == 2 && DynamicLLVM::LLVMIsGlobalConstant(global) && DynamicLLVM::LLVMGetInitializer(global)) {
				constants.push_back(global);
			}
		}
		for (auto constant: constants) {
			if (needsWords(constant, DynamicLLVM::LLVMGlobalGetValueType(constant)) && canConvert(constant)) {
				convertConstant(constant);
			}
		}
		DynamicLLVM::LLVMDisposeBuilder(_builder);
	}

	void placeImageblock(LLVMValueRef global) {
		_words = global;
		_wordsType = nullptr;
		_builder = DynamicLLVM::LLVMCreateBuilderInContext(_context);
		convertUses(global, number(0, _int64));
		DynamicLLVM::LLVMDisposeBuilder(_builder);
	}

	// Chooses what a kernel's threadgroup memory argument is an array of, and moves its uses to `global`, a variable in
	// threadgroup memory that stands for it. The argument is a bare address: how the function reaches the memory says what
	// it holds. An element type that every use agrees with is kept. Otherwise the memory is an array of the narrowest
	// integers that are accessed, and wider accesses are made of several. (They cannot be the 32-bit words of the other
	// variables: a part of a word would be stored by reading and writing the whole of it, while another thread of the
	// threadgroup may store the rest of it.) `declared` is the type the source gives the elements, or nullptr. Returns the
	// element type.
	LLVMTypeRef placeThreadgroupArgument(LLVMValueRef argument, LLVMValueRef global, LLVMTypeRef declared) {
		std::vector<LLVMTypeRef> candidates;
		collectElementTypes(argument, candidates);
		if (declared) {
			candidates.push_back(declared);
		}
		_exact = true;
		LLVMTypeRef element = nullptr;
		for (auto candidate: candidates) {
			auto size = sizeOf(candidate);
			if (size != 0 && !needsWords(argument, DynamicLLVM::LLVMArrayType(candidate, static_cast<unsigned>(threadgroupMemoryBound / size + 1)))) {
				element = candidate;
				break;
			}
		}
		_exact = false;
		_unit = 4;
		_atomics = false;
		if (!element && !candidates.empty() && canConvert(argument, true) && (!_atomics || _unit == 4)) {
			element = DynamicLLVM::LLVMIntTypeInContext(_context, _unit * 8);
			_words = global;
			_wordsType = nullptr;
			_builder = DynamicLLVM::LLVMCreateBuilderInContext(_context);
			convertUses(argument, number(0, _int64));
			DynamicLLVM::LLVMDisposeBuilder(_builder);
			_builder = nullptr;
			return element;
		}
		DynamicLLVM::LLVMReplaceAllUsesWith(argument, global);
		// a use that the element type has no translation for is reported where it is translated
		return element ? element : !candidates.empty() ? candidates.front() : _int32;
	}

	// What the translation takes the threadgroup memory of an argument to hold at most, in bytes: the length is only
	// known when a dispatch is encoded.
	static constexpr uint64_t threadgroupMemoryBound = 1 << 20;

private:
	LLVMModuleRef _module;
	LLVMContextRef _context;
	LLVMTargetDataRef _layout;
	// the size of the integers that words are, in bytes
	unsigned _unit = 4;
	// whether canConvert() found atomic functions
	bool _atomics = false;
	// whether needsWords() also asks for loads and stores of exactly the types that are there, and for steps of exactly
	// the elements that are stepped over
	bool _exact = false;
	LLVMTypeRef _int32;
	LLVMTypeRef _int64;
	LLVMBuilderRef _builder = nullptr;
	LLVMValueRef _words = nullptr;
	LLVMTypeRef _wordsType = nullptr;

	uint64_t sizeOf(LLVMTypeRef type) {
		return DynamicLLVM::LLVMABISizeOfType(_layout, type);
	}

	// The opcode of an instruction or of a constant expression, or 0.
	static unsigned opcodeOf(LLVMValueRef value) {
		switch (DynamicLLVM::LLVMGetValueKind(value)) {
			case LLVMInstructionValueKind:
				return DynamicLLVM::LLVMGetInstructionOpcode(value);
			case LLVMConstantExprValueKind:
				return DynamicLLVM::LLVMGetConstOpcode(value);
			default:
				return 0;
		}
	}

	// The first member or element of an aggregate, or nullptr for anything else.
	static LLVMTypeRef firstPart(LLVMTypeRef type) {
		switch (DynamicLLVM::LLVMGetTypeKind(type)) {
			case LLVMArrayTypeKind:
			case LLVMVectorTypeKind:
				return DynamicLLVM::LLVMGetElementType(type);
			case LLVMStructTypeKind:
				return DynamicLLVM::LLVMCountStructElementTypes(type) ? DynamicLLVM::LLVMStructGetTypeAtIndex(type, 0) : nullptr;
			default:
				return nullptr;
		}
	}

	// The outermost member or element of `type` that starts at byte `offset`, or nullptr when that is inside of a scalar.
	LLVMTypeRef partAt(LLVMTypeRef type, uint64_t offset) {
		while (type && offset != 0) {
			if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMStructTypeKind) {
				unsigned member = 0;
				for (unsigned i = 0; i < DynamicLLVM::LLVMCountStructElementTypes(type); ++i) {
					if (DynamicLLVM::LLVMOffsetOfElement(_layout, type, i) <= offset) {
						member = i;
					}
				}
				auto inner = firstPart(type) ? DynamicLLVM::LLVMStructGetTypeAtIndex(type, member) : nullptr;
				offset -= inner ? DynamicLLVM::LLVMOffsetOfElement(_layout, type, member) : 0;
				type = inner;
			} else {
				type = firstPart(type);
				offset %= type ? sizeOf(type) : 1;
			}
		}
		return type;
	}

	// Whether a value of type `accessed` is the whole of `type` or of its first member or element.
	static bool startsWith(LLVMTypeRef type, LLVMTypeRef accessed) {
		while (type && type != accessed) {
			type = firstPart(type);
		}
		return type;
	}

	// The types that the memory at `address` may be an array of: what is stepped over, then what is loaded and stored.
	void collectElementTypes(LLVMValueRef address, std::vector<LLVMTypeRef>& types) {
		std::vector<LLVMTypeRef> accessed;
		auto add = [](std::vector<LLVMTypeRef>& to, LLVMTypeRef type) {
			if (std::find(to.begin(), to.end(), type) == to.end()) {
				to.push_back(type);
			}
		};
		for (auto use = DynamicLLVM::LLVMGetFirstUse(address); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			switch (opcodeOf(user)) {
				case LLVMBitCast:
					collectElementTypes(user, types);
					break;
				case LLVMGetElementPtr: {
					auto stepped = DynamicLLVM::LLVMGetGEPSourceElementType(user);
					// the compiler also writes a constant offset as a number of bytes, whatever is there
					if (DynamicLLVM::LLVMGetNumOperands(user) == 2 && isByte(stepped) && DynamicLLVM::LLVMIsAConstantInt(DynamicLLVM::LLVMGetOperand(user, 1))) {
						collectElementTypes(user, accessed);
					} else {
						add(types, stepped);
					}
				} break;
				case LLVMLoad:
					add(accessed, DynamicLLVM::LLVMTypeOf(user));
					break;
				case LLVMStore:
					if (DynamicLLVM::LLVMGetOperand(user, 1) == address) {
						add(accessed, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(user, 0)));
					}
					break;
				case LLVMCall:
					if (auto number = atomicNumber(user)) {
						add(accessed, number);
					}
					break;
				default:
					break;
			}
		}
		for (auto type: accessed) {
			add(types, type);
		}
	}

	static bool isByte(LLVMTypeRef type) {
		return DynamicLLVM::LLVMGetTypeKind(type) == LLVMIntegerTypeKind && DynamicLLVM::LLVMGetIntTypeWidth(type) == 8;
	}

	// The type of the number in threadgroup memory that a call works on when it is one of the atomic functions
	// (air.atomic.local.<operation>...<type>), or nullptr.
	LLVMTypeRef atomicNumber(LLVMValueRef call) {
		auto callee = DynamicLLVM::LLVMGetCalledValue(call);
		size_t length = 0;
		auto text = callee && DynamicLLVM::LLVMGetValueKind(callee) == LLVMFunctionValueKind ? DynamicLLVM::LLVMGetValueName2(callee, &length) : nullptr;
		std::string_view name(text ? text : "", text ? length : 0);
		if (name.substr(0, 17) != "air.atomic.local.") {
			return nullptr;
		}
		auto type = name.substr(name.rfind('.') + 1);
		return type == "i32" ? _int32 : type == "f32" ? DynamicLLVM::LLVMFloatTypeInContext(_context) : nullptr;
	}

	static bool hasElements(LLVMTypeRef type) {
		auto kind = DynamicLLVM::LLVMGetTypeKind(type);
		return kind == LLVMArrayTypeKind || kind == LLVMVectorTypeKind;
	}

	// Whether something is reached through `address`, which points at a `type` in a variable, that logicalGEPPath and
	// the loads and stores of reinterpreted objects have no translation for. `element` says whether the `type` is an
	// element of an array or a vector, so that a step past it leads to another one.
	bool needsWords(LLVMValueRef address, LLVMTypeRef type, bool element = false) {
		for (auto use = DynamicLLVM::LLVMGetFirstUse(address); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (opcodeOf(user) == LLVMBitCast && needsWords(user, type, element)) {
				return true;
			}
			if (_exact) {
				LLVMTypeRef accessed = nullptr;
				if (opcodeOf(user) == LLVMLoad) {
					accessed = DynamicLLVM::LLVMTypeOf(user);
				} else if (opcodeOf(user) == LLVMStore) {
					accessed = DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(user, 0));
				} else if (opcodeOf(user) == LLVMCall) {
					accessed = atomicNumber(user);
				}
				if (accessed && !startsWith(type, accessed)) {
					return true;
				}
			}
			if (opcodeOf(user) != LLVMGetElementPtr) {
				continue;
			}
			auto sourceType = DynamicLLVM::LLVMGetGEPSourceElementType(user);
			auto first = DynamicLLVM::LLVMGetOperand(user, 1);
			int operands = DynamicLLVM::LLVMGetNumOperands(user);
			bool bytes = isByte(sourceType);
			auto target = type;
			bool targetIsElement = element;
			if (bytes && operands == 2 && type != sourceType) {
				if (!DynamicLLVM::LLVMIsAConstantInt(first)) {
					return true;
				}
				auto offset = DynamicLLVM::LLVMConstIntGetSExtValue(first);
				auto size = static_cast<int64_t>(sizeOf(type));
				if (offset < 0 || offset >= size) {
					if (!element || size == 0) {
						return true;
					}
					// the same place in another element
					offset = (offset % size + size) % size;
				}
				target = partAt(type, offset);
				if (!target) {
					return true;
				}
				targetIsElement = target == type && element;
			} else {
				while (target && target != sourceType) {
					targetIsElement = hasElements(target);
					target = firstPart(target);
				}
				if (!target) {
					return true;
				}
				bool steps = !DynamicLLVM::LLVMIsAConstantInt(first) || DynamicLLVM::LLVMConstIntGetSExtValue(first) != 0;
				if (steps && !targetIsElement) {
					return true;
				}
				// a step may lead out of an element's own parts into the next element
				if (steps && _exact && target != type && (element || target != firstPart(type))) {
					return true;
				}
				for (int i = 2; i < operands; ++i) {
					auto index = DynamicLLVM::LLVMGetOperand(user, i);
					// The compiler steps through an array of vectors by an index of a component of the first one too,
					// when the source reads the array as one of scalars.
					if (_exact && DynamicLLVM::LLVMGetTypeKind(target) == LLVMVectorTypeKind &&
						(!DynamicLLVM::LLVMIsAConstantInt(index) || DynamicLLVM::LLVMConstIntGetZExtValue(index) >= DynamicLLVM::LLVMGetVectorSize(target))) {
						return true;
					}
					targetIsElement = hasElements(target);
					target = DynamicLLVM::LLVMGetTypeKind(target) == LLVMStructTypeKind
						? DynamicLLVM::LLVMStructGetTypeAtIndex(target, DynamicLLVM::LLVMConstIntGetZExtValue(index))
						: DynamicLLVM::LLVMGetElementType(target);
				}
			}
			if (needsWords(user, target, targetIsElement)) {
				return true;
			}
		}
		return false;
	}

	// The width of a number that can be put together from words, or 0.
	static unsigned numberWidth(LLVMTypeRef type) {
		switch (DynamicLLVM::LLVMGetTypeKind(type)) {
			case LLVMHalfTypeKind:
				return 16;
			case LLVMFloatTypeKind:
				return 32;
			case LLVMIntegerTypeKind: {
				auto width = DynamicLLVM::LLVMGetIntTypeWidth(type);
				return width == 8 || width == 16 || width == 32 || width == 64 ? width : 0;
			}
			default:
				return 0;
		}
	}

	static bool isNumbers(LLVMTypeRef type) {
		return numberWidth(DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind ? DynamicLLVM::LLVMGetElementType(type) : type) != 0;
	}

	static bool isLifetimeMarker(LLVMValueRef inst) {
		if (opcodeOf(inst) != LLVMCall) {
			return false;
		}
		auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
		size_t length = 0;
		auto name = callee && DynamicLLVM::LLVMGetValueKind(callee) == LLVMFunctionValueKind ? DynamicLLVM::LLVMGetValueName2(callee, &length) : nullptr;
		return name && std::string_view(name, length).substr(0, 14) == "llvm.lifetime.";
	}

	// `threadgroup` is for threadgroup memory: the unit becomes as narrow as the narrowest number that is accessed, and
	// atomic functions can be used on the units.
	bool canConvert(LLVMValueRef address, bool threadgroup = false) {
		auto access = [&](LLVMTypeRef type, uint64_t alignment) {
			if (!isNumbers(type)) {
				return false;
			}
			if (threadgroup) {
				auto width = numberWidth(DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind ? DynamicLLVM::LLVMGetElementType(type) : type) / 8;
				_unit = static_cast<unsigned>(std::min<uint64_t>({ _unit, width, alignment ? alignment : width }));
			}
			return true;
		};
		for (auto use = DynamicLLVM::LLVMGetFirstUse(address); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			switch (opcodeOf(user)) {
				case LLVMGetElementPtr:
					if (DynamicLLVM::LLVMGetOperand(user, 0) != address || !canConvert(user, threadgroup)) {
						return false;
					}
					break;
				case LLVMBitCast:
					// from a pointer to a pointer: the same address
					if (!canConvert(user, threadgroup)) {
						return false;
					}
					break;
				case LLVMLoad:
					if ((DynamicLLVM::LLVMGetVolatile(user) && !threadgroup) || !access(DynamicLLVM::LLVMTypeOf(user), DynamicLLVM::LLVMGetAlignment(user))) {
						return false;
					}
					break;
				case LLVMStore: {
					auto value = DynamicLLVM::LLVMGetOperand(user, 0);
					if (value == address || (DynamicLLVM::LLVMGetVolatile(user) && !threadgroup) || !access(DynamicLLVM::LLVMTypeOf(value), DynamicLLVM::LLVMGetAlignment(user))) {
						return false;
					}
				} break;
				default:
					if (threadgroup && opcodeOf(user) == LLVMCall && atomicNumber(user) && DynamicLLVM::LLVMGetOperand(user, 0) == address) {
						_atomics = true;
					} else if (!isLifetimeMarker(user)) {
						return false;
					}
			}
		}
		return true;
	}

	LLVMValueRef number(uint64_t value, LLVMTypeRef type) {
		return DynamicLLVM::LLVMConstInt(type, value, false);
	}

	LLVMValueRef add(LLVMValueRef offset, uint64_t bytes) {
		return bytes ? DynamicLLVM::LLVMBuildAdd(_builder, offset, number(bytes, _int64), "") : offset;
	}

	LLVMValueRef asOffset(LLVMValueRef index) {
		auto width = DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(index));
		return width < 64 ? DynamicLLVM::LLVMBuildSExt(_builder, index, _int64, "") : index;
	}

	// The address of the word that holds the byte at `offset`.
	LLVMValueRef wordAt(LLVMValueRef offset) {
		LLVMValueRef indices[] = { number(0, _int64), DynamicLLVM::LLVMBuildLShr(_builder, offset, number(_unit == 4 ? 2 : _unit == 2 ? 1 : 0, _int64), "") };
		if (!_wordsType) {
			// the length of threadgroup memory is not part of the variable's type
			return DynamicLLVM::LLVMBuildGEP2(_builder, wordType(), _words, &indices[1], 1, "");
		}
		return DynamicLLVM::LLVMBuildGEP2(_builder, _wordsType, _words, indices, 2, "");
	}

	LLVMTypeRef wordType() {
		return DynamicLLVM::LLVMIntTypeInContext(_context, _unit * 8);
	}

	LLVMValueRef loadWord(LLVMValueRef offset) {
		auto word = DynamicLLVM::LLVMBuildLoad2(_builder, wordType(), wordAt(offset), "");
		DynamicLLVM::LLVMSetAlignment(word, _unit);
		return word;
	}

	void storeWord(LLVMValueRef offset, LLVMValueRef word) {
		DynamicLLVM::LLVMSetAlignment(DynamicLLVM::LLVMBuildStore(_builder, word, wordAt(offset)), _unit);
	}

	// How far the byte at `offset` is shifted in its word.
	LLVMValueRef shiftAt(LLVMValueRef offset) {
		auto byte = DynamicLLVM::LLVMBuildAnd(_builder, DynamicLLVM::LLVMBuildTrunc(_builder, offset, _int32, ""), number(3, _int32), "");
		return DynamicLLVM::LLVMBuildShl(_builder, byte, number(3, _int32), "");
	}

	// The unsigned integer of `bytes` bytes at `offset`, which is a multiple of `alignment`. An integer that may lie across
	// two words is put together from halves.
	LLVMValueRef loadInteger(LLVMValueRef offset, unsigned bytes, uint64_t alignment) {
		auto type = DynamicLLVM::LLVMIntTypeInContext(_context, bytes * 8);
		if (bytes == _unit && alignment >= _unit) {
			return loadWord(offset);
		}
		if (bytes < _unit && (bytes == 1 || alignment >= 2)) {
			return DynamicLLVM::LLVMBuildTrunc(_builder, DynamicLLVM::LLVMBuildLShr(_builder, loadWord(offset), shiftAt(offset), ""), type, "");
		}
		auto half = bytes / 2;
		auto low = DynamicLLVM::LLVMBuildZExt(_builder, loadInteger(offset, half, alignment), type, "");
		auto high = DynamicLLVM::LLVMBuildZExt(_builder, loadInteger(add(offset, half), half, std::min<uint64_t>(alignment, half)), type, "");
		return DynamicLLVM::LLVMBuildOr(_builder, low, DynamicLLVM::LLVMBuildShl(_builder, high, number(half * 8, type), ""), "");
	}

	void storeInteger(LLVMValueRef offset, LLVMValueRef value, unsigned bytes, uint64_t alignment) {
		if (bytes == _unit && alignment >= _unit) {
			storeWord(offset, value);
			return;
		}
		if (bytes < _unit && (bytes == 1 || alignment >= 2)) {
			auto shift = shiftAt(offset);
			auto taken = DynamicLLVM::LLVMBuildShl(_builder, number(bytes == 1 ? 0xff : 0xffff, _int32), shift, "");
			auto kept = DynamicLLVM::LLVMBuildAnd(_builder, loadWord(offset), DynamicLLVM::LLVMBuildXor(_builder, taken, number(0xffffffff, _int32), ""), "");
			auto placed = DynamicLLVM::LLVMBuildShl(_builder, DynamicLLVM::LLVMBuildZExt(_builder, value, _int32, ""), shift, "");
			storeWord(offset, DynamicLLVM::LLVMBuildOr(_builder, kept, placed, ""));
			return;
		}
		auto half = bytes / 2;
		auto type = DynamicLLVM::LLVMTypeOf(value);
		auto halfType = DynamicLLVM::LLVMIntTypeInContext(_context, half * 8);
		storeInteger(offset, DynamicLLVM::LLVMBuildTrunc(_builder, value, halfType, ""), half, alignment);
		auto high = DynamicLLVM::LLVMBuildLShr(_builder, value, number(half * 8, type), "");
		storeInteger(add(offset, half), DynamicLLVM::LLVMBuildTrunc(_builder, high, halfType, ""), half, std::min<uint64_t>(alignment, half));
	}

	// The alignment that is known `offset` bytes after an address with alignment `alignment`.
	static uint64_t alignmentAfter(uint64_t alignment, uint64_t offset) {
		return offset ? std::min(alignment, offset & ~(offset - 1)) : alignment;
	}

	LLVMValueRef loadNumber(LLVMValueRef offset, LLVMTypeRef type, uint64_t alignment) {
		auto value = loadInteger(offset, numberWidth(type) / 8, alignment);
		return DynamicLLVM::LLVMTypeOf(value) == type ? value : DynamicLLVM::LLVMBuildBitCast(_builder, value, type, "");
	}

	void storeNumber(LLVMValueRef offset, LLVMValueRef value, uint64_t alignment) {
		auto width = numberWidth(DynamicLLVM::LLVMTypeOf(value));
		auto integerType = DynamicLLVM::LLVMIntTypeInContext(_context, width);
		if (DynamicLLVM::LLVMTypeOf(value) != integerType) {
			value = DynamicLLVM::LLVMBuildBitCast(_builder, value, integerType, "");
		}
		storeInteger(offset, value, width / 8, alignment);
	}

	void convertLoad(LLVMValueRef load, LLVMValueRef offset) {
		auto type = DynamicLLVM::LLVMTypeOf(load);
		uint64_t alignment = DynamicLLVM::LLVMGetAlignment(load);
		LLVMValueRef value = nullptr;
		if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind) {
			auto element = DynamicLLVM::LLVMGetElementType(type);
			auto stride = numberWidth(element) / 8;
			value = DynamicLLVM::LLVMGetUndef(type);
			for (unsigned i = 0; i < DynamicLLVM::LLVMGetVectorSize(type); ++i) {
				auto lane = loadNumber(add(offset, i * stride), element, alignmentAfter(alignment, i * stride));
				value = DynamicLLVM::LLVMBuildInsertElement(_builder, value, lane, number(i, _int32), "");
			}
		} else {
			value = loadNumber(offset, type, alignment);
		}
		DynamicLLVM::LLVMReplaceAllUsesWith(load, value);
	}

	void convertStore(LLVMValueRef store, LLVMValueRef offset) {
		auto value = DynamicLLVM::LLVMGetOperand(store, 0);
		auto type = DynamicLLVM::LLVMTypeOf(value);
		uint64_t alignment = DynamicLLVM::LLVMGetAlignment(store);
		if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind) {
			auto stride = numberWidth(DynamicLLVM::LLVMGetElementType(type)) / 8;
			for (unsigned i = 0; i < DynamicLLVM::LLVMGetVectorSize(type); ++i) {
				auto lane = DynamicLLVM::LLVMBuildExtractElement(_builder, value, number(i, _int32), "");
				storeNumber(add(offset, i * stride), lane, alignmentAfter(alignment, i * stride));
			}
		} else {
			storeNumber(offset, value, alignment);
		}
	}

	// The byte offset in the variable of the address that `element` computes from one at `offset`.
	LLVMValueRef offsetOf(LLVMValueRef element, LLVMValueRef offset) {
		auto type = DynamicLLVM::LLVMGetGEPSourceElementType(element);
		for (int i = 1; i < DynamicLLVM::LLVMGetNumOperands(element); ++i) {
			auto index = DynamicLLVM::LLVMGetOperand(element, i);
			if (i > 1 && DynamicLLVM::LLVMGetTypeKind(type) == LLVMStructTypeKind) {
				auto member = DynamicLLVM::LLVMConstIntGetZExtValue(index);
				offset = add(offset, DynamicLLVM::LLVMOffsetOfElement(_layout, type, member));
				type = DynamicLLVM::LLVMStructGetTypeAtIndex(type, member);
				continue;
			}
			if (i > 1) {
				type = DynamicLLVM::LLVMGetElementType(type);
			}
			auto step = DynamicLLVM::LLVMBuildMul(_builder, asOffset(index), number(sizeOf(type), _int64), "");
			offset = DynamicLLVM::LLVMBuildAdd(_builder, offset, step, "");
		}
		return offset;
	}

	void convertUses(LLVMValueRef address, LLVMValueRef offset) {
		std::vector<LLVMValueRef> users;
		for (auto use = DynamicLLVM::LLVMGetFirstUse(address); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			users.push_back(DynamicLLVM::LLVMGetUser(use));
		}
		for (auto user: users) {
			// the offset of a constant expression is a constant, which the builder computes without adding instructions
			bool instruction = DynamicLLVM::LLVMGetValueKind(user) == LLVMInstructionValueKind;
			if (instruction) {
				DynamicLLVM::LLVMPositionBuilderBefore(_builder, user);
			}
			switch (opcodeOf(user)) {
				case LLVMGetElementPtr:
					convertUses(user, offsetOf(user, offset));
					if (DynamicLLVM::LLVMGetFirstUse(user)) {
						instruction = false;
					}
					break;
				case LLVMBitCast:
					convertUses(user, offset);
					if (DynamicLLVM::LLVMGetFirstUse(user)) {
						instruction = false;
					}
					break;
				case LLVMLoad:
					convertLoad(user, offset);
					break;
				case LLVMStore:
					convertStore(user, offset);
					break;
				default:
					if (opcodeOf(user) == LLVMCall && atomicNumber(user)) {
						// it stays, and works on the word itself
						DynamicLLVM::LLVMSetOperand(user, 0, wordAt(offset));
						instruction = false;
					} else if (opcodeOf(user) == LLVMCall) {
						auto callee = DynamicLLVM::LLVMGetCalledValue(user);
						size_t length = 0;
						auto name = callee ? DynamicLLVM::LLVMGetValueName2(callee, &length) : nullptr;
						static constexpr std::string_view slicePrefix = "air.write_imageblock_slice_to_texture_";
						if (name && std::string_view(name, length).substr(0, slicePrefix.size()) == slicePrefix) {
							instruction = false;
						}
					}
					// anything else is a lifetime marker
					break;
			}
			if (instruction) {
				DynamicLLVM::LLVMInstructionEraseFromParent(user);
			}
		}
	}

	void convert(LLVMValueRef variable) {
		auto size = sizeOf(DynamicLLVM::LLVMGetAllocatedType(variable));
		DynamicLLVM::LLVMPositionBuilderBefore(_builder, variable);
		_wordsType = DynamicLLVM::LLVMArrayType(_int32, static_cast<unsigned>((size + 3) / 4));
		_words = DynamicLLVM::LLVMBuildAlloca(_builder, _wordsType, "");
		DynamicLLVM::LLVMSetAlignment(_words, 4);
		convertUses(variable, number(0, _int64));
		DynamicLLVM::LLVMInstructionEraseFromParent(variable);
	}

	// Writes the bytes that a constant has in memory to `bytes` at `offset`; padding and undefined values stay zero. False for
	// a constant that is not made of numbers.
	bool writeBytes(LLVMValueRef constant, std::vector<uint8_t>& bytes, uint64_t offset) {
		auto kind = DynamicLLVM::LLVMGetValueKind(constant);
		if (kind == LLVMConstantAggregateZeroValueKind || kind == LLVMUndefValueValueKind || kind == LLVMPoisonValueValueKind) {
			return true;
		}
		auto type = DynamicLLVM::LLVMTypeOf(constant);
		auto typeKind = DynamicLLVM::LLVMGetTypeKind(type);
		if (firstPart(type)) {
			unsigned count = typeKind == LLVMStructTypeKind ? DynamicLLVM::LLVMCountStructElementTypes(type)
				: typeKind == LLVMVectorTypeKind ? DynamicLLVM::LLVMGetVectorSize(type) : DynamicLLVM::LLVMGetArrayLength(type);
			for (unsigned i = 0; i < count; ++i) {
				auto part = DynamicLLVM::LLVMGetAggregateElement(constant, i);
				auto partOffset = typeKind == LLVMStructTypeKind ? DynamicLLVM::LLVMOffsetOfElement(_layout, type, i) : i * sizeOf(firstPart(type));
				if (!part || !writeBytes(part, bytes, offset + partOffset)) {
					return false;
				}
			}
			return true;
		}
		auto width = numberWidth(type);
		uint64_t value = 0;
		if (typeKind == LLVMStructTypeKind || typeKind == LLVMArrayTypeKind) {
			return true;
		} else if (!width) {
			return false;
		} else if (kind == LLVMConstantIntValueKind) {
			value = DynamicLLVM::LLVMConstIntGetZExtValue(constant);
		} else if (kind == LLVMConstantFPValueKind) {
			LLVMBool losesInfo = false;
			auto real = DynamicLLVM::LLVMConstRealGetDouble(constant, &losesInfo);
			if (width == 16) {
				Iridium::Float16 half = real;
				std::memcpy(&value, &half, 2);
			} else {
				float single = static_cast<float>(real);
				std::memcpy(&value, &single, 4);
			}
		} else {
			return false;
		}
		for (unsigned i = 0; i < width / 8; ++i) {
			bytes.at(offset + i) = static_cast<uint8_t>(value >> (8 * i));
		}
		return true;
	}

	void convertConstant(LLVMValueRef constant) {
		auto size = sizeOf(DynamicLLVM::LLVMGlobalGetValueType(constant));
		std::vector<uint8_t> bytes((size + 3) / 4 * 4);
		if (!writeBytes(DynamicLLVM::LLVMGetInitializer(constant), bytes, 0)) {
			return;
		}
		std::vector<LLVMValueRef> words;
		for (size_t i = 0; i < bytes.size(); i += 4) {
			words.push_back(number(bytes[i] | bytes[i + 1] << 8 | bytes[i + 2] << 16 | static_cast<uint32_t>(bytes[i + 3]) << 24, _int32));
		}
		_wordsType = DynamicLLVM::LLVMArrayType(_int32, static_cast<unsigned>(words.size()));
		_words = DynamicLLVM::LLVMAddGlobalInAddressSpace(_module, _wordsType, "", 2);
		DynamicLLVM::LLVMSetInitializer(_words, DynamicLLVM::LLVMConstArray(_int32, words.data(), static_cast<unsigned>(words.size())));
		DynamicLLVM::LLVMSetGlobalConstant(_words, true);
		DynamicLLVM::LLVMSetAlignment(_words, 4);
		convertUses(constant, number(0, _int64));
	}
};

static void keepReinterpretedStorageAsWords(LLVMModuleRef module, LLVMValueRef function, LLVMValueRef imageblock) {
	StorageAsWords storage(module);
	storage.run(function);
	if (imageblock) {
		storage.placeImageblock(imageblock);
	}
}

// The type of the elements of a buffer or threadgroup memory argument, by the name of the type in its description; nullptr
// when it is none of the usual ones.
static LLVMTypeRef declaredElementType(LLVMModuleRef module, LLVMValueRef parameterOperand) {
	auto nameNode = findAIMDValue(parameterOperand, "air.arg_type_name");
	if (!nameNode || !DynamicLLVM::LLVMIsAMDString(nameNode)) {
		return nullptr;
	}
	auto context = DynamicLLVM::LLVMGetModuleContext(module);
	auto name = llvmMDStringToStringView(nameNode);
	std::string_view base;
	size_t count = 0, rows = 1;
	if (splitMetalTypeName(name, base, count, &rows) && rows == 1 && name.substr(0, 7) != "packed_") {
		LLVMTypeRef scalar = nullptr;
		if (base == "float") {
			scalar = DynamicLLVM::LLVMFloatTypeInContext(context);
		} else if (base == "half") {
			scalar = DynamicLLVM::LLVMHalfTypeInContext(context);
		} else if (base == "int" || base == "uint") {
			scalar = DynamicLLVM::LLVMInt32TypeInContext(context);
		} else if (base == "short" || base == "ushort") {
			scalar = DynamicLLVM::LLVMIntTypeInContext(context, 16);
		} else if (base == "char" || base == "uchar") {
			scalar = DynamicLLVM::LLVMIntTypeInContext(context, 8);
		} else if (base == "long" || base == "ulong") {
			scalar = DynamicLLVM::LLVMInt64TypeInContext(context);
		}
		if (scalar) {
			return count == 1 ? scalar : DynamicLLVM::LLVMVectorType(scalar, static_cast<unsigned>(count));
		}
	}
	return DynamicLLVM::LLVMGetTypeByName(module, ("struct." + std::string(name)).c_str());
}

static std::vector<Iridium::StructMemberInfo> airStructMembers(LLVMValueRef node, unsigned depth = 0);

static size_t imageblockMemberOffset(LLVMValueRef value, LLVMTargetDataRef dataLayout, size_t elementSize) {
	int64_t offset = 0;
	auto addOffset = [&](int64_t index, uint64_t stride) {
		int64_t step;
		if (stride > INT64_MAX || __builtin_mul_overflow(index, static_cast<int64_t>(stride), &step)
			|| __builtin_add_overflow(offset, step, &offset)) {
			throw ImpossibleResultID("explicit imageblock slice member offset overflows");
		}
	};
	for (;;) {
		if (DynamicLLVM::LLVMGetValueKind(value) != LLVMInstructionValueKind) {
			throw ImpossibleResultID("explicit imageblock slice pointer does not come from imageblock data()");
		}
		auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(value);
		if (opcode == LLVMCall) {
			size_t length = 0;
			auto called = DynamicLLVM::LLVMGetValueName2(DynamicLLVM::LLVMGetCalledValue(value), &length);
			if (!called || std::string_view(called, length) != "air.imageblock_data") {
				throw ImpossibleResultID("explicit imageblock slice pointer does not come from imageblock data()");
			}
			break;
		}
		if (opcode == LLVMPHI || opcode == LLVMSelect) {
			throw ImpossibleResultID("explicit imageblock slice pointer through phi or select is unsupported");
		}
		if (opcode == LLVMBitCast || opcode == LLVMAddrSpaceCast) {
			value = DynamicLLVM::LLVMGetOperand(value, 0);
			continue;
		}
		if (opcode != LLVMGetElementPtr) {
			throw ImpossibleResultID("explicit imageblock slice pointer has an unsupported operation");
		}
		auto type = DynamicLLVM::LLVMGetGEPSourceElementType(value);
		for (unsigned i = 1; i < DynamicLLVM::LLVMGetNumOperands(value); ++i) {
			auto index = DynamicLLVM::LLVMGetOperand(value, i);
			if (!DynamicLLVM::LLVMIsAConstantInt(index)) {
				throw ImpossibleResultID("explicit imageblock slice member offset is not constant");
			}
			if (DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(index)) > 64) {
				throw ImpossibleResultID("explicit imageblock slice member index is wider than 64 bits");
			}
			auto step = DynamicLLVM::LLVMConstIntGetSExtValue(index);
			if (i == 1) {
				addOffset(step, DynamicLLVM::LLVMABISizeOfType(dataLayout, type));
				continue;
			}
			switch (DynamicLLVM::LLVMGetTypeKind(type)) {
				case LLVMStructTypeKind: {
					if (step < 0 || static_cast<uint64_t>(step) >= DynamicLLVM::LLVMCountStructElementTypes(type)) {
						throw ImpossibleResultID("explicit imageblock slice member index is out of range");
					}
					addOffset(1, DynamicLLVM::LLVMOffsetOfElement(dataLayout, type, static_cast<unsigned>(step)));
					type = DynamicLLVM::LLVMStructGetTypeAtIndex(type, static_cast<unsigned>(step));
					break;
				}
				case LLVMArrayTypeKind:
				case LLVMVectorTypeKind:
					type = DynamicLLVM::LLVMGetElementType(type);
					addOffset(step, DynamicLLVM::LLVMABISizeOfType(dataLayout, type));
					break;
				default:
					throw ImpossibleResultID("explicit imageblock slice pointer indexes a non-aggregate value");
			}
		}
		value = DynamicLLVM::LLVMGetOperand(value, 0);
	}
	if (offset < 0 || static_cast<size_t>(offset) >= elementSize) {
		throw ImpossibleResultID("explicit imageblock slice member offset is outside the element");
	}
	return static_cast<size_t>(offset);
}

static constexpr std::string_view pixelSrgbUnpack = "air.unpack.srgba8unorm.";
static constexpr std::string_view srgbUnpack = "air.unpack.unorm4x8.srgb.";

// Replaces explicit imageblock data pointers with addresses in one workgroup array. The array's
// dispatch-sized SPIR-V type is declared in analyze().
void Iridium::AIR::Function::lowerImageblock() {
	auto module = _module.get();
	LLVMValueRef parameters = nullptr;
	std::vector<LLVMValueRef> entries(DynamicLLVM::LLVMGetNamedMetadataNumOperands(module, "air.kernel"));
	DynamicLLVM::LLVMGetNamedMetadataOperands(module, "air.kernel", entries.data());
	for (auto entry: entries) {
		std::vector<LLVMValueRef> info(DynamicLLVM::LLVMGetMDNodeNumOperands(entry));
		DynamicLLVM::LLVMGetMDNodeOperands(entry, info.data());
		if (info.size() >= 3 && info[0] && info[2]) {
			size_t length = 0;
			auto name = DynamicLLVM::LLVMGetValueName2(info[0], &length);
			if (name && std::string_view(name, length) == _name) {
				parameters = info[2];
				break;
			}
		}
	}
	if (!parameters) {
		return;
	}

	std::vector<LLVMValueRef> descriptions(DynamicLLVM::LLVMGetMDNodeNumOperands(parameters));
	DynamicLLVM::LLVMGetMDNodeOperands(parameters, descriptions.data());
	std::vector<StructMemberInfo> members;
	for (auto description: descriptions) {
		auto info = airParameterOperands(description);
		if (airParameterKind(info) != "air.imageblock") {
			continue;
		}
		auto layout = info.size() > 2 && info[2] && DynamicLLVM::LLVMIsAMDString(info[2])
			? llvmMDStringToStringView(info[2]) : std::string_view();
		if (layout != "explicit") {
			_implicitImageblock = true;
			_implicitImageblockDescription = description;
			continue;
		}
		auto size = findAIMDValue(description, "air.imageblock_data_size");
		if (!size || !DynamicLLVM::LLVMIsAConstantInt(size)) {
			throw ImpossibleResultID("explicit imageblock has no data size");
		}
		size_t elementSize = DynamicLLVM::LLVMConstIntGetZExtValue(size);
		if (elementSize == 0) {
			throw ImpossibleResultID("explicit imageblock data size is zero");
		}
		if (_imageblock.elementSize && _imageblock.elementSize != elementSize) {
			throw ImpossibleResultID("kernel declares explicit imageblocks with different data sizes");
		}
		_imageblock.elementSize = elementSize;
		if (auto layout = findAIMDValue(description, "air.struct_type_info"); layout && !DynamicLLVM::LLVMIsAMDString(layout)) {
			auto fields = airStructMembers(layout);
			members.insert(members.end(), fields.begin(), fields.end());
		}
	}
	if (!_imageblock.elementSize) {
		return;
	}

	auto context = DynamicLLVM::LLVMGetModuleContext(module);
	auto i16 = DynamicLLVM::LLVMIntTypeInContext(context, 16);
	auto i32 = DynamicLLVM::LLVMInt32TypeInContext(context);
	auto byteType = DynamicLLVM::LLVMIntTypeInContext(context, 8);
	_imageblock.global = DynamicLLVM::LLVMAddGlobalInAddressSpace(module, byteType, "", 4);
	auto width = DynamicLLVM::LLVMGetNamedFunction(module, "air.get_imageblock_width");
	if (!width) {
		auto widthType = DynamicLLVM::LLVMFunctionType(i16, nullptr, 0, false);
		width = DynamicLLVM::LLVMAddFunction(module, "air.get_imageblock_width", widthType);
	}
	auto height = DynamicLLVM::LLVMGetNamedFunction(module, "air.get_imageblock_height");
	if (!height) {
		auto heightType = DynamicLLVM::LLVMFunctionType(i16, nullptr, 0, false);
		height = DynamicLLVM::LLVMAddFunction(module, "air.get_imageblock_height", heightType);
	}

	auto dataLayout = DynamicLLVM::LLVMGetModuleDataLayout(module);
	const auto srgbMemberLoad = [&](LLVMValueRef value) {
		if (DynamicLLVM::LLVMGetValueKind(value) != LLVMInstructionValueKind
			|| DynamicLLVM::LLVMGetInstructionOpcode(value) != LLVMLoad) return false;
		try {
			auto offset = imageblockMemberOffset(DynamicLLVM::LLVMGetOperand(value, 0), dataLayout, _imageblock.elementSize);
			return std::any_of(members.begin(), members.end(), [&](const StructMemberInfo& member) {
				return member.offset == offset && std::string_view(member.typeName).substr(0, 12) == "srgba8unorm<";
			});
		} catch (const ImpossibleResultID&) {
			return false;
		}
	};
	const auto unpackPixel = [&](LLVMTypeRef functionType, const std::string& name) {
		auto function = DynamicLLVM::LLVMGetNamedFunction(module, name.c_str());
		return function ? function : DynamicLLVM::LLVMAddFunction(module, name.c_str(), functionType);
	};
	std::vector<LLVMValueRef> calls;
	// QUIRK: the slice ABI passes a cell pointer, but the operation reads a member plane.
	// Evidence: ibshared shares that pointer with ordinary cell access. Test: explicit-imageblock.
	constexpr std::string_view slicePrefix = "air.write_imageblock_slice_to_texture_";
	std::vector<LLVMValueRef> slices;
	for (auto function = DynamicLLVM::LLVMGetFirstFunction(module); function; function = DynamicLLVM::LLVMGetNextFunction(function)) {
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
				if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) continue;
				size_t length = 0;
				auto called = DynamicLLVM::LLVMGetValueName2(DynamicLLVM::LLVMGetCalledValue(inst), &length);
				if (!called) continue;
				auto name = std::string_view(called, length);
				// QUIRK: the sRGB pixel load and the ordinary unpack builtin share an AIR name.
				// Evidence: ibtypes compiler layout and calls. Test: explicit-imageblock-ibtypes.
				if (name.substr(0, srgbUnpack.size()) == srgbUnpack && DynamicLLVM::LLVMGetNumArgOperands(inst) == 1
					&& srgbMemberLoad(DynamicLLVM::LLVMGetOperand(inst, 0))) {
					auto builtin = DynamicLLVM::LLVMGetCalledValue(inst);
					auto pixelName = std::string(pixelSrgbUnpack) + std::string(name.substr(srgbUnpack.size()));
					auto function = unpackPixel(DynamicLLVM::LLVMGlobalGetValueType(builtin), pixelName);
					DynamicLLVM::LLVMSetOperand(inst, DynamicLLVM::LLVMGetNumOperands(inst) - 1, function);
				}
				if (name == "air.imageblock_data") calls.push_back(inst);
				if (name.substr(0, slicePrefix.size()) == slicePrefix) slices.push_back(inst);
			}
		}
	}
	auto builder = DynamicLLVM::LLVMCreateBuilderInContext(context);
	auto disposeBuilder = [](LLVMBuilderRef value) { DynamicLLVM::LLVMDisposeBuilder(value); };
	std::unique_ptr<std::remove_pointer_t<LLVMBuilderRef>, decltype(disposeBuilder)> builderOwner(builder, disposeBuilder);
	std::unordered_map<LLVMValueRef, size_t> memberOffsets;
	for (auto slice: slices) {
		if (DynamicLLVM::LLVMGetNumArgOperands(slice) < 6) {
			throw ImpossibleResultID("explicit imageblock slice write has too few arguments");
		}
		auto value = DynamicLLVM::LLVMGetOperand(slice, 1);
		auto offset = imageblockMemberOffset(value, dataLayout, _imageblock.elementSize);
		DynamicLLVM::LLVMPositionBuilderBefore(builder, slice);
		LLVMValueRef plane = _imageblock.global;
		if (offset != 0) {
			auto byteOffset = DynamicLLVM::LLVMConstInt(DynamicLLVM::LLVMInt64TypeInContext(context), static_cast<uint64_t>(offset), false);
			plane = DynamicLLVM::LLVMBuildGEP2(builder, byteType, _imageblock.global, &byteOffset, 1, "");
		}
		if (DynamicLLVM::LLVMTypeOf(plane) != DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(slice, 1))) {
			throw ImpossibleResultID("explicit imageblock slice member pointer has the wrong address space");
		}
		DynamicLLVM::LLVMSetOperand(slice, 1, plane);
		memberOffsets.emplace(slice, static_cast<size_t>(offset));
	}
	for (auto call: calls) {
		if (DynamicLLVM::LLVMGetNumArgOperands(call) < 3) {
			throw ImpossibleResultID("air.imageblock_data has too few arguments");
		}
		for (unsigned argument: { 1u, 2u }) {
			auto value = DynamicLLVM::LLVMGetOperand(call, argument);
			if (!DynamicLLVM::LLVMIsAConstantInt(value) || DynamicLLVM::LLVMConstIntGetZExtValue(value) != 0) {
				throw ImpossibleResultID("multisample explicit imageblocks are not supported");
			}
		}
		DynamicLLVM::LLVMPositionBuilderBefore(builder, call);
		auto coordinate = DynamicLLVM::LLVMGetOperand(call, 0);
		auto zero = DynamicLLVM::LLVMConstInt(i32, 0, false);
		auto one = DynamicLLVM::LLVMConstInt(i32, 1, false);
		auto x = DynamicLLVM::LLVMBuildZExt(builder, DynamicLLVM::LLVMBuildExtractElement(builder, coordinate, zero, ""), i32, "");
		auto y = DynamicLLVM::LLVMBuildZExt(builder, DynamicLLVM::LLVMBuildExtractElement(builder, coordinate, one, ""), i32, "");
		auto imageblockWidth16 = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(width), width, nullptr, 0, "");
		auto imageblockWidth = DynamicLLVM::LLVMBuildZExt(builder, imageblockWidth16, i32, "");
		auto cell = DynamicLLVM::LLVMBuildAdd(builder, DynamicLLVM::LLVMBuildMul(builder, y, imageblockWidth, ""), x, "");
		auto byteOffset = DynamicLLVM::LLVMBuildMul(builder, cell,
			DynamicLLVM::LLVMConstInt(i32, _imageblock.elementSize, false), "");
		auto pointer = DynamicLLVM::LLVMBuildGEP2(builder, byteType, _imageblock.global, &byteOffset, 1, "");
		DynamicLLVM::LLVMReplaceAllUsesWith(call, pointer);
		DynamicLLVM::LLVMInstructionEraseFromParent(call);
	}

	for (auto call: slices) {
		size_t length = 0;
		auto sliceFunction = DynamicLLVM::LLVMGetCalledValue(call);
		auto rawName = DynamicLLVM::LLVMGetValueName2(sliceFunction, &length);
		auto name = rawName ? std::string_view(rawName, length) : std::string_view();
		auto suffix = name.substr(slicePrefix.size());
		if (suffix.substr(0, 5) == "2d_ms") {
			throw ImpossibleResultID("multisampled explicit imageblock slice destinations are not supported");
		}
		enum class TextureKind { D1, D1Array, D2, D2Array, D3, Cube };
		TextureKind textureKind;
		std::string textureClass;
		auto takeClass = [&](std::string_view spelling, TextureKind kind, const char* airClass) {
			if (suffix.substr(0, spelling.size()) != spelling || suffix.size() <= spelling.size()
				|| suffix[spelling.size()] != '.') return false;
			textureKind = kind;
			textureClass = airClass;
			suffix.remove_prefix(spelling.size());
			return true;
		};
		if (!takeClass("1d_array", TextureKind::D1Array, "texture_1d_array")
			&& !takeClass("2d_array", TextureKind::D2Array, "texture_2d_array")
			&& !takeClass("1d", TextureKind::D1, "texture_1d")
			&& !takeClass("2d", TextureKind::D2, "texture_2d")
			&& !takeClass("3d", TextureKind::D3, "texture_3d")
			&& !takeClass("cube", TextureKind::Cube, "texture_cube")) {
			throw ImpossibleResultID("unsupported explicit imageblock slice texture type");
		}
		bool extraCoordinate = textureKind == TextureKind::D1Array || textureKind == TextureKind::D2Array
			|| textureKind == TextureKind::Cube;
		if (DynamicLLVM::LLVMGetNumArgOperands(call) != (extraCoordinate ? 10 : 9)) {
			throw ImpossibleResultID("explicit imageblock slice write has an unsupported argument count");
		}
		const unsigned dimensions = textureKind == TextureKind::D1 || textureKind == TextureKind::D1Array ? 1
			: textureKind == TextureKind::D3 ? 3 : 2;
		auto destinationType = dimensions == 1 ? i32 : DynamicLLVM::LLVMVectorType(i32, dimensions);
		auto coordinateType = DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(call, 5));
		auto coordinateToken = airTypeToken(coordinateType);
		auto shortType = dimensions == 1 ? i16 : DynamicLLVM::LLVMVectorType(i16, dimensions);
		const bool shortCoordinates = coordinateType == shortType;
		if (!shortCoordinates && coordinateType != destinationType) {
			throw ImpossibleResultID("explicit imageblock slice has an unsupported destination coordinate type " + coordinateToken);
		}
		if (extraCoordinate && DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(call, 6)) != i16
			&& DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(call, 6)) != i32) {
			throw ImpossibleResultID("explicit imageblock slice layer or face must be i16 or i32");
		}
		// QUIRK: a final i16 denotes an integer member. The coordinate width is in the operand.
		// Evidence: s_ushort and s_short compiler fixtures. Test: explicit-imageblock.
		auto elementToken = suffix.substr(suffix.rfind('.') + 1);
		auto pixel = findPixelFormat(elementToken);
		unsigned componentCount = pixel ? pixel->channels : 1;
		LLVMTypeRef scalarType = nullptr;
		auto memberOffset = memberOffsets.at(call);
		if (pixel) {
			for (const auto& member: members) {
				if (member.offset != memberOffset ||
					member.typeName.compare(0, pixel->name.size(), pixel->name) != 0) continue;
				auto aluType = std::string_view(member.typeName).substr(pixel->name.size());
				auto type = aluType.substr(0, 5) == "<half" ? DynamicLLVM::LLVMHalfTypeInContext(context)
					: aluType.substr(0, 6) == "<float" ? DynamicLLVM::LLVMFloatTypeInContext(context) : nullptr;
				if (scalarType && scalarType != type) {
					throw ImpossibleResultID("explicit imageblock slice has ambiguous pixel data type metadata");
				}
				scalarType = type;
			}
			if (!scalarType) {
				throw ImpossibleResultID("explicit imageblock slice has no ALU type for pixel data type " + std::string(pixel->name));
			}
		} else {
			if (elementToken.size() > 2 && elementToken[0] == 'v') {
				if (elementToken[1] != '2' && elementToken[1] != '4') {
					throw ImpossibleResultID("explicit imageblock slice member must be a scalar, 2-vector or 4-vector");
				}
				componentCount = elementToken[1] - '0';
				elementToken.remove_prefix(2);
			}
			if (elementToken == "f16") scalarType = DynamicLLVM::LLVMHalfTypeInContext(context);
			if (elementToken == "f32") scalarType = DynamicLLVM::LLVMFloatTypeInContext(context);
			if (elementToken == "i16") scalarType = i16;
			if (elementToken == "i32") scalarType = i32;
			if (!scalarType) {
				throw ImpossibleResultID("unsupported explicit imageblock slice member type " + std::string(elementToken));
			}
		}
		auto valueType = componentCount == 1 ? scalarType : DynamicLLVM::LLVMVectorType(scalarType, componentCount);
		auto storageType = pixel ? DynamicLLVM::LLVMIntTypeInContext(context, pixel->wordBits) : valueType;
		if (DynamicLLVM::LLVMABISizeOfType(dataLayout, storageType) > _imageblock.elementSize - memberOffset) {
			throw ImpossibleResultID("explicit imageblock slice member extends outside the element");
		}
		auto typeToken = airTypeToken(valueType);
		auto writeName = std::string("air.write_") + textureClass + "." + typeToken;
		auto writeFunction = DynamicLLVM::LLVMGetNamedFunction(module, writeName.c_str());
		if (!writeFunction) {
			std::vector<LLVMTypeRef> writeParameters { DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(call, 0)), destinationType };
			if (extraCoordinate) writeParameters.push_back(i32);
			writeParameters.insert(writeParameters.end(), { valueType, i32, i32 });
			auto writeType = DynamicLLVM::LLVMFunctionType(DynamicLLVM::LLVMGetReturnType(DynamicLLVM::LLVMGlobalGetValueType(sliceFunction)),
				writeParameters.data(), static_cast<unsigned>(writeParameters.size()), false);
			writeFunction = DynamicLLVM::LLVMAddFunction(module, writeName.c_str(), writeType);
		}

		auto helperType = DynamicLLVM::LLVMGlobalGetValueType(sliceFunction);
		auto helperName = std::string("__iridium_write_imageblock_slice_") + textureClass + "_" + typeToken;
		auto helper = DynamicLLVM::LLVMAddFunction(module, helperName.c_str(), helperType);
		auto textureType = DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(call, 0));
		auto sizeQuery = [&](const std::string& queryName, bool takesLevel) {
			auto function = DynamicLLVM::LLVMGetNamedFunction(module, queryName.c_str());
			if (function) return function;
			std::vector<LLVMTypeRef> parameters { textureType };
			if (takesLevel) parameters.push_back(i32);
			auto functionType = DynamicLLVM::LLVMFunctionType(i32, parameters.data(),
				static_cast<unsigned>(parameters.size()), false);
			return DynamicLLVM::LLVMAddFunction(module, queryName.c_str(), functionType);
		};
		auto getWidth = sizeQuery(std::string("air.get_width_") + textureClass, true);
		auto getHeight = textureKind == TextureKind::D1 || textureKind == TextureKind::D1Array ? nullptr
			: sizeQuery(std::string("air.get_height_") + textureClass, true);
		auto getDepth = textureKind == TextureKind::D3 ? sizeQuery("air.get_depth_texture_3d", true) : nullptr;
		auto getArraySize = textureKind == TextureKind::D1Array || textureKind == TextureKind::D2Array
			? sizeQuery(std::string("air.get_array_size_") + textureClass, false) : nullptr;
		auto alwaysInline = DynamicLLVM::LLVMGetEnumAttributeKindForName("alwaysinline", 12);
		DynamicLLVM::LLVMAddAttributeAtIndex(helper, LLVMAttributeFunctionIndex,
			DynamicLLVM::LLVMCreateEnumAttribute(context, alwaysInline, 0));
		auto entry = DynamicLLVM::LLVMAppendBasicBlockInContext(context, helper, "entry");
		auto header = DynamicLLVM::LLVMAppendBasicBlockInContext(context, helper, "header");
		auto body = DynamicLLVM::LLVMAppendBasicBlockInContext(context, helper, "body");
		auto write = DynamicLLVM::LLVMAppendBasicBlockInContext(context, helper, "write");
		auto nextBlock = DynamicLLVM::LLVMAppendBasicBlockInContext(context, helper, "next");
		auto done = DynamicLLVM::LLVMAppendBasicBlockInContext(context, helper, "done");

		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, entry);
		DynamicLLVM::LLVMBuildBr(builder, header);
		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, header);
		auto index = DynamicLLVM::LLVMBuildPhi(builder, i32, "index");
		auto zero32 = DynamicLLVM::LLVMConstInt(i32, 0, false);
		auto one32 = DynamicLLVM::LLVMConstInt(i32, 1, false);
		auto imageblockWidth16 = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(width), width, nullptr, 0, "");
		auto imageblockHeight16 = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(height), height, nullptr, 0, "");
		auto imageblockWidth = DynamicLLVM::LLVMBuildZExt(builder, imageblockWidth16, i32, "");
		auto imageblockHeight = DynamicLLVM::LLVMBuildZExt(builder, imageblockHeight16, i32, "");
		auto sourceCoordinateType = DynamicLLVM::LLVMVectorType(i32, 2);
		auto zeroCoordinate = DynamicLLVM::LLVMConstNull(sourceCoordinateType);
		auto fullExtent = DynamicLLVM::LLVMGetUndef(sourceCoordinateType);
		fullExtent = DynamicLLVM::LLVMBuildInsertElement(builder, fullExtent, imageblockWidth, zero32, "");
		fullExtent = DynamicLLVM::LLVMBuildInsertElement(builder, fullExtent, imageblockHeight, one32, "");
		auto sourceOrigin = DynamicLLVM::LLVMBuildZExt(builder, DynamicLLVM::LLVMGetParam(helper, 3), sourceCoordinateType, "");
		auto sourceExtent = DynamicLLVM::LLVMBuildZExt(builder, DynamicLLVM::LLVMGetParam(helper, 4), sourceCoordinateType, "");
		sourceOrigin = DynamicLLVM::LLVMBuildSelect(builder, DynamicLLVM::LLVMGetParam(helper, 2), sourceOrigin, zeroCoordinate, "");
		sourceExtent = DynamicLLVM::LLVMBuildSelect(builder, DynamicLLVM::LLVMGetParam(helper, 2), sourceExtent, fullExtent, "");
		auto extentWidth = DynamicLLVM::LLVMBuildExtractElement(builder, sourceExtent, zero32, "");
		auto extentHeight = DynamicLLVM::LLVMBuildExtractElement(builder, sourceExtent, one32, "");
		auto count = DynamicLLVM::LLVMBuildMul(builder, extentWidth, extentHeight, "");
		auto inside = DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, index, count, "");
		DynamicLLVM::LLVMBuildCondBr(builder, inside, body, done);

		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, body);
		auto x = DynamicLLVM::LLVMBuildURem(builder, index, extentWidth, "");
		auto y = DynamicLLVM::LLVMBuildUDiv(builder, index, extentWidth, "");
		LLVMValueRef coordinate = index;
		if (dimensions != 1) {
			coordinate = DynamicLLVM::LLVMGetUndef(destinationType);
			coordinate = DynamicLLVM::LLVMBuildInsertElement(builder, coordinate, x, zero32, "");
			coordinate = DynamicLLVM::LLVMBuildInsertElement(builder, coordinate, y, one32, "");
			if (dimensions == 3) {
				coordinate = DynamicLLVM::LLVMBuildInsertElement(builder, coordinate, zero32,
					DynamicLLVM::LLVMConstInt(i32, 2, false), "");
			}
		}
		auto destinationOrigin = DynamicLLVM::LLVMGetParam(helper, 5);
		if (shortCoordinates) destinationOrigin = DynamicLLVM::LLVMBuildZExt(builder, destinationOrigin, destinationType, "");
		coordinate = DynamicLLVM::LLVMBuildAdd(builder, coordinate, destinationOrigin, "");
		auto destinationX = destinationType == i32 ? coordinate
			: DynamicLLVM::LLVMBuildExtractElement(builder, coordinate, zero32, "");
		LLVMValueRef sizeArguments[] = { DynamicLLVM::LLVMGetParam(helper, 0), zero32 };
		auto textureWidth = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(getWidth),
			getWidth, sizeArguments, 2, "");
		auto destinationInBounds = DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, destinationX, textureWidth, "");
		if (getHeight) {
			auto destinationY = DynamicLLVM::LLVMBuildExtractElement(builder, coordinate, one32, "");
			auto textureHeight = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(getHeight),
				getHeight, sizeArguments, 2, "");
			destinationInBounds = DynamicLLVM::LLVMBuildAnd(builder, destinationInBounds,
				DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, destinationY, textureHeight, ""), "");
		}
		if (getDepth) {
			auto destinationZ = DynamicLLVM::LLVMBuildExtractElement(builder, coordinate,
				DynamicLLVM::LLVMConstInt(i32, 2, false), "");
			auto textureDepth = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(getDepth),
				getDepth, sizeArguments, 2, "");
			destinationInBounds = DynamicLLVM::LLVMBuildAnd(builder, destinationInBounds,
				DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, destinationZ, textureDepth, ""), "");
		}
		if (extraCoordinate) {
			auto layer = DynamicLLVM::LLVMGetParam(helper, 6);
			auto layerType = DynamicLLVM::LLVMTypeOf(layer);
			if (DynamicLLVM::LLVMGetTypeKind(layerType) == LLVMIntegerTypeKind
				&& DynamicLLVM::LLVMGetIntTypeWidth(layerType) < 32) layer = DynamicLLVM::LLVMBuildZExt(builder, layer, i32, "");
			LLVMValueRef limit = DynamicLLVM::LLVMConstInt(i32, 6, false);
			if (getArraySize) {
				LLVMValueRef arrayArguments[] = { DynamicLLVM::LLVMGetParam(helper, 0) };
				limit = DynamicLLVM::LLVMBuildCall2(builder,
					DynamicLLVM::LLVMGlobalGetValueType(getArraySize), getArraySize, arrayArguments, 1, "");
			}
			destinationInBounds = DynamicLLVM::LLVMBuildAnd(builder, destinationInBounds,
				DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, layer, limit, ""), "");
		}
		auto sourceCoordinate = DynamicLLVM::LLVMBuildAdd(builder,
			DynamicLLVM::LLVMBuildInsertElement(builder,
				DynamicLLVM::LLVMBuildInsertElement(builder, DynamicLLVM::LLVMGetUndef(sourceCoordinateType), x, zero32, ""), y, one32, ""),
			sourceOrigin, "");
		auto sourceX = DynamicLLVM::LLVMBuildExtractElement(builder, sourceCoordinate, zero32, "");
		auto sourceY = DynamicLLVM::LLVMBuildExtractElement(builder, sourceCoordinate, one32, "");
		auto sourceInBounds = DynamicLLVM::LLVMBuildAnd(builder,
			DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, sourceX, imageblockWidth, ""),
			DynamicLLVM::LLVMBuildICmp(builder, LLVMIntULT, sourceY, imageblockHeight, ""), "");
		auto inBounds = DynamicLLVM::LLVMBuildAnd(builder, sourceInBounds, destinationInBounds, "");
		DynamicLLVM::LLVMBuildCondBr(builder, inBounds, write, nextBlock);

		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, write);
		auto sourceIndex = DynamicLLVM::LLVMBuildAdd(builder,
			DynamicLLVM::LLVMBuildMul(builder, sourceY, imageblockWidth, ""), sourceX, "");
		auto byteOffset = DynamicLLVM::LLVMBuildMul(builder, sourceIndex,
			DynamicLLVM::LLVMConstInt(i32, _imageblock.elementSize, false), "");
		auto source = DynamicLLVM::LLVMBuildGEP2(builder, byteType,
			DynamicLLVM::LLVMGetParam(helper, 1), &byteOffset, 1, "");
		auto value = DynamicLLVM::LLVMBuildLoad2(builder, storageType, source, "");
		DynamicLLVM::LLVMSetAlignment(value, 1);
		if (pixel) {
			auto unpackName = pixel->encoding == PixelEncoding::Srgb ? std::string(pixelSrgbUnpack) + typeToken
				: "air.unpack." + std::string(pixel->air) + "." + typeToken;
			auto unpackType = DynamicLLVM::LLVMFunctionType(valueType, &storageType, 1, false);
			auto unpack = unpackPixel(unpackType, unpackName);
			value = DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(unpack), unpack, &value, 1, "");
		}
		std::vector<LLVMValueRef> writeArguments { DynamicLLVM::LLVMGetParam(helper, 0), coordinate };
		if (extraCoordinate) {
			auto layer = DynamicLLVM::LLVMGetParam(helper, 6);
			auto layerType = DynamicLLVM::LLVMTypeOf(layer);
			if (DynamicLLVM::LLVMGetTypeKind(layerType) == LLVMIntegerTypeKind
				&& DynamicLLVM::LLVMGetIntTypeWidth(layerType) < 32) layer = DynamicLLVM::LLVMBuildZExt(builder, layer, i32, "");
			writeArguments.push_back(layer);
		}
		writeArguments.insert(writeArguments.end(), { value, DynamicLLVM::LLVMGetParam(helper, extraCoordinate ? 7 : 6),
			DynamicLLVM::LLVMGetParam(helper, extraCoordinate ? 9 : 8) });
		DynamicLLVM::LLVMBuildCall2(builder, DynamicLLVM::LLVMGlobalGetValueType(writeFunction), writeFunction,
			writeArguments.data(), static_cast<unsigned>(writeArguments.size()), "");
		DynamicLLVM::LLVMBuildBr(builder, nextBlock);

		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, nextBlock);
		auto next = DynamicLLVM::LLVMBuildAdd(builder, index, one32, "");
		DynamicLLVM::LLVMBuildBr(builder, header);
		LLVMValueRef incomingValues[] = { zero32, next };
		LLVMBasicBlockRef incomingBlocks[] = { entry, nextBlock };
		DynamicLLVM::LLVMAddIncoming(index, incomingValues, incomingBlocks, 2);

		DynamicLLVM::LLVMPositionBuilderAtEnd(builder, done);
		DynamicLLVM::LLVMBuildRetVoid(builder);

		DynamicLLVM::LLVMPositionBuilderBefore(builder, call);
		std::vector<LLVMValueRef> arguments(extraCoordinate ? 10 : 9);
		for (unsigned i = 0; i < arguments.size(); ++i) arguments[i] = DynamicLLVM::LLVMGetOperand(call, i);
		DynamicLLVM::LLVMBuildCall2(builder, helperType, helper, arguments.data(), static_cast<unsigned>(arguments.size()), "");
		DynamicLLVM::LLVMInstructionEraseFromParent(call);
	}
}

// A threadgroup memory argument of a kernel (threadgroup T* [[threadgroup(n)]] in MSL) is described like a buffer, but
// points into address space 3: it has no address that Vulkan could pass. Each becomes a global in that address space,
// which stands for memory whose length is only known at a dispatch, so that it is translated like the threadgroup
// variables a kernel declares. analyze() declares it as an array sized by a specialization constant.
void Iridium::AIR::Function::lowerThreadgroupArguments() {
	auto module = _module.get();
	LLVMValueRef parameters = nullptr;
	std::vector<LLVMValueRef> entries(DynamicLLVM::LLVMGetNamedMetadataNumOperands(module, "air.kernel"));
	DynamicLLVM::LLVMGetNamedMetadataOperands(module, "air.kernel", entries.data());
	for (auto entry: entries) {
		std::vector<LLVMValueRef> info(DynamicLLVM::LLVMGetMDNodeNumOperands(entry));
		DynamicLLVM::LLVMGetMDNodeOperands(entry, info.data());
		if (info.size() >= 3 && info[0] == _function && info[2]) {
			parameters = info[2];
		}
	}
	if (!parameters) {
		return;
	}
	std::vector<LLVMValueRef> descriptions(DynamicLLVM::LLVMGetMDNodeNumOperands(parameters));
	DynamicLLVM::LLVMGetMDNodeOperands(parameters, descriptions.data());
	auto layout = DynamicLLVM::LLVMGetModuleDataLayout(module);
	auto parameterCount = DynamicLLVM::LLVMCountParams(_function);

	for (size_t i = 0; i < descriptions.size() && i < parameterCount; ++i) {
		auto parameter = DynamicLLVM::LLVMGetParam(_function, static_cast<unsigned>(i));
		auto type = DynamicLLVM::LLVMTypeOf(parameter);
		if (DynamicLLVM::LLVMGetTypeKind(type) != LLVMPointerTypeKind || DynamicLLVM::LLVMGetPointerAddressSpace(type) != 3) {
			continue;
		}
		auto indexNode = findAIMDValue(descriptions[i], "air.location_index");
		if (!indexNode || !DynamicLLVM::LLVMIsAConstantInt(indexNode)) {
			throw ImpossibleResultID("threadgroup memory argument has no air.location_index");
		}
		ThreadgroupArgument argument {};
		argument.parameter = i;
		argument.index = DynamicLLVM::LLVMConstIntGetZExtValue(indexNode);
		if (argument.index > maxThreadgroupArgumentIndex) {
			throw ImpossibleResultID("threadgroup memory argument index out of range");
		}
		argument.global = DynamicLLVM::LLVMAddGlobalInAddressSpace(module, DynamicLLVM::LLVMInt32TypeInContext(_context.get()), "", 3);
		argument.elementType = StorageAsWords(module).placeThreadgroupArgument(parameter, argument.global, declaredElementType(module, descriptions[i]));
		argument.elementSize = DynamicLLVM::LLVMABISizeOfType(layout, argument.elementType);
		if (argument.elementSize == 0) {
			throw ImpossibleResultID("threadgroup memory argument with elements of no size");
		}
		_threadgroupArguments.push_back(argument);
	}
}

// The access chain from a local variable or global constant to what a getelementptr (or a chain of them) points at.
// LLVM addresses memory as bytes: a getelementptr may step its pointer by whole objects of its source element type
// (the first index), and a pointer into an array may be stepped to another element of that array. A local or constant
// object has no address, so such a step is expressed in the object's own access chain: the pointer is first moved to
// the first element of what it points at until that is the source element type, and the first index is then added to
// the index of the array (or vector) that element is in. A step that leaves the object (a nonzero first index on a
// pointer to the whole object) has no access chain.
struct LogicalPath {
	Iridium::SPIRV::ResultID root = Iridium::SPIRV::ResultIDInvalid;
	Iridium::SPIRV::StorageClass storageClass {};
	std::vector<Iridium::SPIRV::ResultID> indices;
	// the type each index steps out of; one more than the indices: the last is what the path points at
	std::vector<Iridium::SPIRV::ResultID> types;
	// whether an index steps into an array or vector, which may be moved by a first index
	std::vector<bool> elementSteps;
	// for an index that steps into a struct, the member (always a constant); 0 for the others
	std::vector<uint32_t> members;
};

static bool isGetElementPtr(LLVMValueRef value) {
	auto kind = DynamicLLVM::LLVMGetValueKind(value);
	return (kind == LLVMInstructionValueKind && DynamicLLVM::LLVMGetInstructionOpcode(value) == LLVMGetElementPtr) ||
		(kind == LLVMConstantExprValueKind && DynamicLLVM::LLVMGetConstOpcode(value) == LLVMGetElementPtr);
}

// An index as a 64-bit signed integer, which every index can be added in.
static Iridium::SPIRV::ResultID wideIndex(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID index) {
	using namespace Iridium::SPIRV;
	auto signed64Type = builder.declareType(Type(Type::IntegerTag {}, 64, true));
	auto type = builder.reverseLookupType(builder.lookupResultType(index));
	if (!type || type->backingType != Type::BackingType::Integer) {
		throw ImpossibleResultID("getelementptr index of an unknown type");
	}
	if (type->scalarWidth == 64) {
		return index;
	}
	auto wide = builder.encodeArithUnop(Opcode::SConvert, signed64Type, index);
	builder.setResultType(wide, signed64Type);
	return wide;
}

static LogicalPath logicalGEPPath(Iridium::SPIRV::Builder& builder, LLVMValueRef pointer) {
	using namespace Iridium::SPIRV;
	if (!isGetElementPtr(pointer)) {
		LogicalPath path;
		path.root = llvmValueToResultID(builder, pointer);
		auto type = builder.reverseLookupType(builder.lookupResultType(path.root));
		if (!type || type->backingType != Type::BackingType::Pointer || !isLogicalStorageClass(type->pointerStorageClass)) {
			throw ImpossibleResultID("getelementptr base has no recorded pointer type");
		}
		path.storageClass = type->pointerStorageClass;
		path.types.push_back(type->targetType);
		return path;
	}
	auto path = logicalGEPPath(builder, DynamicLLVM::LLVMGetOperand(pointer, 0));
	LayoutFreeScope layoutFree(true);
	auto int32Type = builder.declareType(Type(Type::IntegerTag {}, 32, true));
	auto sourceType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetGEPSourceElementType(pointer), true);
	// what an index into `type` steps to, and whether that is an element of an array or vector
	auto step = [&](ResultID type, LLVMValueRef llvmIndex, bool& element) {
		auto info = *builder.reverseLookupType(type);
		element = info.backingType == Type::BackingType::Array || info.backingType == Type::BackingType::Vector;
		if (element) {
			return info.targetType;
		}
		if (info.backingType != Type::BackingType::Structure) {
			throw ImpossibleResultID("getelementptr descends into a non-aggregate type");
		}
		uint64_t member = 0;
		if (llvmIndex) {
			if (!DynamicLLVM::LLVMIsAConstantInt(llvmIndex)) {
				throw ImpossibleResultID("getelementptr into a struct with a non-constant index");
			}
			member = DynamicLLVM::LLVMConstIntGetZExtValue(llvmIndex);
		}
		if (member >= info.structureMembers.size()) {
			throw ImpossibleResultID("getelementptr selects a member a struct does not have");
		}
		return info.structureMembers[member].id;
	};
	auto llvmSourceType = DynamicLLVM::LLVMGetGEPSourceElementType(pointer);
	auto first = DynamicLLVM::LLVMGetOperand(pointer, 1);
	bool byteStep = DynamicLLVM::LLVMGetTypeKind(llvmSourceType) == LLVMIntegerTypeKind && DynamicLLVM::LLVMGetIntTypeWidth(llvmSourceType) == 8
		&& DynamicLLVM::LLVMGetNumOperands(pointer) == 2 && path.types.back() != sourceType;
	if (byteStep) {
		// from an array of bytes to one of them, which may be a variable one
		auto object = *builder.reverseLookupType(path.types.back());
		byteStep = object.backingType != Type::BackingType::Array || object.targetType != sourceType;
	}
	if (byteStep) {
		// a step by a constant number of bytes, as LLVM writes a constant offset: it is followed through the members
		// and elements of the object to the outermost one that starts at that byte
		if (!DynamicLLVM::LLVMIsAConstantInt(first)) {
			throw ImpossibleResultID("getelementptr steps a local or constant object by a variable number of bytes");
		}
		int64_t offset = DynamicLLVM::LLVMConstIntGetSExtValue(first);
		// A step past what the pointer points at is first made relative to what encloses it, up to an array (or
		// vector): an element of it is then chosen by adding to its index.
		auto signed64Type = builder.declareType(Type(Type::IntegerTag {}, 64, true));
		while (offset < 0 || static_cast<uint64_t>(offset) >= allocationSize(*builder.reverseLookupType(path.types.back()))) {
			if (path.indices.empty()) {
				throw ImpossibleResultID("getelementptr steps past a local or constant object");
			}
			auto index = path.indices.back();
			bool element = path.elementSteps.back();
			auto member = path.members.back();
			path.indices.pop_back();
			path.elementSteps.pop_back();
			path.members.pop_back();
			path.types.pop_back();
			auto parent = *builder.reverseLookupType(path.types.back());
			if (!element) {
				// from a member, the offset is its offset in the struct plus the step
				offset += static_cast<int64_t>(parent.structureMembers.at(member).offset);
				continue;
			}
			auto elementInfo = *builder.reverseLookupType(parent.targetType);
			int64_t stride = static_cast<int64_t>(parent.backingType == Type::BackingType::Array ? allocationSize(elementInfo) : elementInfo.size);
			int64_t elements = offset >= 0 ? offset / stride : -((-offset + stride - 1) / stride);
			offset -= elements * stride;
			auto sum = builder.encodeArithBinop(Opcode::IAdd, signed64Type, wideIndex(builder, index), builder.declareConstantScalar<int64_t>(elements));
			builder.setResultType(sum, signed64Type);
			path.indices.push_back(sum);
			path.elementSteps.push_back(true);
			path.members.push_back(0);
			path.types.push_back(parent.targetType);
		}
		while (offset != 0) {
			auto info = *builder.reverseLookupType(path.types.back());
			uint32_t index = 0;
			ResultID inner = ResultIDInvalid;
			bool element = false;
			if (info.backingType == Type::BackingType::Structure) {
				for (uint32_t i = 0; i < info.structureMembers.size(); ++i) {
					if (info.structureMembers[i].offset <= static_cast<uint64_t>(offset)) {
						index = i;
					}
				}
				if (info.structureMembers.empty()) {
					throw ImpossibleResultID("getelementptr steps into an empty struct");
				}
				inner = info.structureMembers[index].id;
				offset -= info.structureMembers[index].offset;
			} else if (info.backingType == Type::BackingType::Array || info.backingType == Type::BackingType::Vector) {
				auto elementInfo = *builder.reverseLookupType(info.targetType);
				auto stride = info.backingType == Type::BackingType::Array ? allocationSize(elementInfo) : elementInfo.size;
				index = static_cast<uint32_t>(offset / stride);
				inner = info.targetType;
				offset -= static_cast<int64_t>(index) * stride;
				element = true;
			} else {
				throw ImpossibleResultID("getelementptr steps into the middle of a value of a local or constant object");
			}
			path.indices.push_back(builder.declareConstantScalar<int32_t>(static_cast<int32_t>(index)));
			builder.setResultType(path.indices.back(), int32Type);
			path.elementSteps.push_back(element);
			path.members.push_back(element ? 0 : index);
			path.types.push_back(inner);
		}
		return path;
	}
	while (path.types.back() != sourceType) {
		bool element = false;
		auto inner = step(path.types.back(), nullptr, element);
		if (!element && builder.reverseLookupType(path.types.back())->backingType != Type::BackingType::Structure) {
			throw ImpossibleResultID("getelementptr reinterprets a local or constant object");
		}
		path.indices.push_back(builder.declareConstantScalar<int32_t>(0));
		builder.setResultType(path.indices.back(), int32Type);
		path.elementSteps.push_back(element);
		path.members.push_back(0);
		path.types.push_back(inner);
	}
	if (!DynamicLLVM::LLVMIsAConstantInt(first) || DynamicLLVM::LLVMConstIntGetSExtValue(first) != 0) {
		if (path.indices.empty() || !path.elementSteps.back()) {
			throw ImpossibleResultID("getelementptr steps past a local or constant object");
		}
		auto firstID = llvmValueToResultID(builder, first);
		if (builder.lookupResultType(firstID) == ResultIDInvalid) {
			builder.setResultType(firstID, llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(first)));
		}
		auto signed64Type = builder.declareType(Type(Type::IntegerTag {}, 64, true));
		auto sum = builder.encodeArithBinop(Opcode::IAdd, signed64Type, wideIndex(builder, path.indices.back()), wideIndex(builder, firstID));
		builder.setResultType(sum, signed64Type);
		path.indices.back() = sum;
	}
	auto operandCount = DynamicLLVM::LLVMGetNumOperands(pointer);
	for (int i = 2; i < operandCount; ++i) {
		auto llvmIndex = DynamicLLVM::LLVMGetOperand(pointer, i);
		bool element = false;
		auto inner = step(path.types.back(), llvmIndex, element);
		auto index = llvmValueToResultID(builder, llvmIndex);
		if (builder.lookupResultType(index) == ResultIDInvalid) {
			builder.setResultType(index, llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(llvmIndex)));
		}
		path.indices.push_back(index);
		path.elementSteps.push_back(element);
		path.members.push_back(element ? 0 : static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(llvmIndex)));
		path.types.push_back(inner);
	}
	return path;
}

// Lowers an llvm.memcpy that copies more than the local or constant object one of its pointers points at, when that
// object is an element of an array: the copy goes on into the elements after it, as the bytes of an array follow each
// other. It is split into a copy per element, the other pointer stepped by the elements' size (a device or constant
// pointer by bytes, a pointer into another array of the same elements by elements), each lowered as any copy is.
// False if neither pointer is such an element.
static bool emitArraySpanMemcpy(
	Iridium::SPIRV::Builder& builder,
	LLVMValueRef llvmDst,
	LLVMValueRef llvmSrc,
	Iridium::SPIRV::ResultID dstID,
	Iridium::SPIRV::ResultID srcID,
	uint64_t bytes,
	uint64_t dstAlign,
	uint64_t srcAlign
) {
	using namespace Iridium::SPIRV;
	struct Span {
		bool spans = false;
		ResultID array = ResultIDInvalid;
		StorageClass storageClass {};
		ResultID first = ResultIDInvalid;
		ResultID elementType = ResultIDInvalid;
		uint64_t stride = 0;
		uint32_t entryCount = 0;
	};
	auto spanOf = [&](LLVMValueRef value, ResultID id) {
		Span span;
		auto pointerType = builder.reverseLookupType(builder.lookupResultType(id));
		if (!pointerType || pointerType->backingType != Type::BackingType::Pointer || !isLogicalStorageClass(pointerType->pointerStorageClass)) {
			return span;
		}
		auto target = builder.reverseLookupType(pointerType->targetType);
		if (!target || bytes <= allocationSize(*target) || !isGetElementPtr(value)) {
			return span;
		}
		auto path = logicalGEPPath(builder, value);
		if (path.indices.empty() || !path.elementSteps.back()) {
			return span;
		}
		auto parent = *builder.reverseLookupType(path.types[path.types.size() - 2]);
		if (parent.backingType != Type::BackingType::Array) {
			return span;
		}
		span.spans = true;
		span.storageClass = path.storageClass;
		span.array = path.root;
		if (path.indices.size() > 1) {
			auto arrayPointerType = builder.declareType(Type(Type::PointerTag {}, path.storageClass, path.types[path.types.size() - 2], 8));
			span.array = builder.encodeAccessChain(arrayPointerType, path.root, std::vector<ResultID>(path.indices.begin(), path.indices.end() - 1));
			builder.setResultType(span.array, arrayPointerType);
		}
		span.first = wideIndex(builder, path.indices.back());
		span.elementType = path.types.back();
		span.stride = allocationSize(*builder.reverseLookupType(span.elementType));
		span.entryCount = parent.entryCount;
		return span;
	};
	auto dstSpan = spanOf(llvmDst, dstID);
	auto srcSpan = spanOf(llvmSrc, srcID);
	if (!dstSpan.spans && !srcSpan.spans) {
		return false;
	}
	auto storageClassOf = [&](ResultID id) {
		return builder.reverseLookupType(builder.lookupResultType(id))->pointerStorageClass;
	};
	if (dstSpan.spans && srcSpan.spans ? dstSpan.elementType != srcSpan.elementType
		: storageClassOf(dstSpan.spans ? srcID : dstID) != StorageClass::PhysicalStorageBuffer) {
		throw ImpossibleResultID("llvm.memcpy past an element of a local or constant array, to or from other than device memory or the same elements");
	}
	auto& span = dstSpan.spans ? dstSpan : srcSpan;
	if ((bytes + span.stride - 1) / span.stride > span.entryCount) {
		throw ImpossibleResultID("llvm.memcpy copies more than a local or constant array holds");
	}
	auto signed64Type = builder.declareType(Type(Type::IntegerTag {}, 64, true));
	auto element = [&](const Span& from, uint64_t k) {
		auto index = builder.encodeArithBinop(Opcode::IAdd, signed64Type, from.first, builder.declareConstantScalar<int64_t>(static_cast<int64_t>(k)));
		builder.setResultType(index, signed64Type);
		auto elementPointerType = builder.declareType(Type(Type::PointerTag {}, from.storageClass, from.elementType, 8));
		auto pointer = builder.encodeAccessChain(elementPointerType, from.array, { index });
		builder.setResultType(pointer, elementPointerType);
		return pointer;
	};
	auto stepped = [&](ResultID pointer, uint64_t offset) {
		auto pointerType = builder.lookupResultType(pointer);
		return offset ? offsetPhysicalPointer(builder, pointer, pointerType, offset) : pointer;
	};
	// what a pointer promised to be aligned to is, `offset` bytes on
	auto alignmentAt = [](uint64_t alignment, uint64_t offset) -> uint64_t {
		return alignment && offset ? std::gcd(alignment, offset) : alignment;
	};
	for (uint64_t k = 0; k * span.stride < bytes; ++k) {
		uint64_t offset = k * span.stride;
		uint64_t length = std::min(span.stride, bytes - offset);
		auto dst = dstSpan.spans ? element(dstSpan, k) : stepped(dstID, offset);
		auto src = srcSpan.spans ? element(srcSpan, k) : stepped(srcID, offset);
		emitMemcpy(builder, dst, src, length, dstSpan.spans ? 0 : alignmentAt(dstAlign, offset), srcSpan.spans ? 0 : alignmentAt(srcAlign, offset));
	}
	return true;
}

static Iridium::SPIRV::ResultID llvmGEPToResultID(Iridium::SPIRV::Builder& builder, LLVMValueRef inst) {
	using namespace Iridium;
	auto base = DynamicLLVM::LLVMGetOperand(inst, 0);

	// With opaque pointers LLVMTypeOf(inst) is just the
	// pointer, so the result pointee is recovered from the
	// instruction's source element type: the first index
	// steps the pointer itself, and each later index
	// descends one level into an aggregate.
	auto currentType = DynamicLLVM::LLVMGetGEPSourceElementType(inst);
	if (!currentType) {
		throw ImpossibleResultID("getelementptr has no source element type");
	}

	std::vector<SPIRV::ResultID> indices;
	auto operandCount = DynamicLLVM::LLVMGetNumOperands(inst);
	if (operandCount < 2) {
		throw ImpossibleResultID("getelementptr without indices");
	}

	for (size_t i = 1; i < operandCount; ++i) {
		auto llindex = DynamicLLVM::LLVMGetOperand(inst, i);
		if (i == 1) {
			auto indexType = DynamicLLVM::LLVMTypeOf(llindex);
			if (DynamicLLVM::LLVMGetTypeKind(indexType) != LLVMIntegerTypeKind) {
				throw ImpossibleResultID("getelementptr first index is not an integer");
			}
			auto width = DynamicLLVM::LLVMGetIntTypeWidth(indexType);
			if (width != 8 && width != 16 && width != 32 && width != 64) {
				throw ImpossibleResultID("unsupported getelementptr first index width");
			}
			auto index = llvmValueToResultID(builder, llindex);
			if (width < 64) {
				auto signed64Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, true));
				index = builder.encodeArithUnop(SPIRV::Opcode::SConvert, signed64Type, index);
				builder.setResultType(index, signed64Type);
			}
			indices.push_back(index);
		} else {
			indices.push_back(llvmValueToResultID(builder, llindex));
		}

		if (i > 1) {
			switch (DynamicLLVM::LLVMGetTypeKind(currentType)) {
				case LLVMArrayTypeKind:
				case LLVMVectorTypeKind:
					currentType = DynamicLLVM::LLVMGetElementType(currentType);
					break;

				case LLVMStructTypeKind: {
					auto indexValue = DynamicLLVM::LLVMIsAConstantInt(llindex)
						? DynamicLLVM::LLVMConstIntGetZExtValue(llindex)
						: 0;
					auto fieldType = DynamicLLVM::LLVMStructGetTypeAtIndex(currentType, indexValue);
					if (!fieldType) {
						throw ImpossibleResultID("getelementptr into a struct with a non-constant index");
					}
					currentType = fieldType;
				} break;

				default:
					throw ImpossibleResultID("getelementptr descends into a non-aggregate type");
			}
		}
	}

	auto tmp2 = llvmValueToResultID(builder, base);
	auto origTypeID = builder.lookupResultType(tmp2);
	auto maybeOrigType = builder.reverseLookupType(origTypeID);
	if (!maybeOrigType || maybeOrigType->backingType != SPIRV::Type::BackingType::Pointer) {
		throw ImpossibleResultID("getelementptr base has no recorded pointer type");
	}
	auto origType = *maybeOrigType;
	bool logical = isLogicalStorageClass(origType.pointerStorageClass);
	LayoutFreeScope layoutFree(logical);

	bool physical = origType.pointerStorageClass == SPIRV::StorageClass::PhysicalStorageBuffer;

	// ensure the resulting pointer storage class is the same as the input pointer storage class
	auto resultType = physical
		? physicalPointerType(builder)
		: builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, origType.pointerStorageClass, llvmTypeToSPIRVType(builder, currentType, logical), 8));

	auto uint64Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, false));

	SPIRV::ResultID resID = SPIRV::ResultIDInvalid;

	if (physical) {
		// A physical pointer carries no layout to index through, and the
		// instruction's source element type need not be the pointee the
		// pointer was declared with (a buffer of float4x4 can be addressed
		// as floats or float4s). Compute the byte offset from the source
		// element type's own layout.
		auto sourceType = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetGEPSourceElementType(inst), true));
		auto offset = builder.encodeArithBinop(SPIRV::Opcode::IMul, uint64Type, indices[0], builder.declareConstantScalar<uint64_t>(allocationSize(sourceType)));
		auto layoutType = DynamicLLVM::LLVMGetGEPSourceElementType(inst);

		for (size_t i = 2; i < operandCount; ++i) {
			auto llindex = DynamicLLVM::LLVMGetOperand(inst, i);
			auto layout = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, layoutType, true));
			SPIRV::ResultID step = SPIRV::ResultIDInvalid;

			switch (DynamicLLVM::LLVMGetTypeKind(layoutType)) {
				case LLVMStructTypeKind: {
					if (!DynamicLLVM::LLVMIsAConstantInt(llindex)) {
						throw ImpossibleResultID("getelementptr into a struct with a non-constant index");
					}
					auto member = DynamicLLVM::LLVMConstIntGetZExtValue(llindex);
					step = builder.declareConstantScalar<uint64_t>(layout.structureMembers.at(member).offset);
					layoutType = DynamicLLVM::LLVMStructGetTypeAtIndex(layoutType, member);
				} break;

				case LLVMArrayTypeKind:
				case LLVMVectorTypeKind: {
					auto elementType = DynamicLLVM::LLVMGetElementType(layoutType);
					auto element = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, elementType, true));
					auto stride = DynamicLLVM::LLVMGetTypeKind(layoutType) == LLVMArrayTypeKind
						? allocationSize(element)
						: element.size;
					auto index = indices[i - 1];
					auto indexWidth = DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(llindex));
					if (indexWidth < 64) {
						auto signed64Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, true));
						index = builder.encodeArithUnop(SPIRV::Opcode::SConvert, signed64Type, index);
						builder.setResultType(index, signed64Type);
					}
					step = builder.encodeArithBinop(SPIRV::Opcode::IMul, uint64Type, index, builder.declareConstantScalar<uint64_t>(stride));
					layoutType = elementType;
				} break;

				default:
					throw ImpossibleResultID("getelementptr descends into a non-aggregate type");
			}

			offset = builder.encodeArithBinop(SPIRV::Opcode::IAdd, uint64Type, offset, step);
		}

		auto asInteger = builder.encodeConvertPtrToU(uint64Type, tmp2);
		auto added = builder.encodeArithBinop(SPIRV::Opcode::IAdd, uint64Type, asInteger, offset);
		resID = builder.encodeConvertUToPtr(resultType, added);
	} else if (logical) {
		// A local variable or global constant has no address to offset. A getelementptr that starts with a
		// zero index into an object of its source element type becomes an access chain through the remaining
		// indices; any other is expressed in the access chain of the object it points into (see logicalGEPPath).
		auto first = DynamicLLVM::LLVMGetOperand(inst, 1);
		bool firstIsZero = DynamicLLVM::LLVMIsAConstantInt(first) && DynamicLLVM::LLVMConstIntGetZExtValue(first) == 0;
		if (firstIsZero && llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetGEPSourceElementType(inst), true) == origType.targetType) {
			indices.erase(indices.begin());
			resID = indices.empty() ? tmp2 : builder.encodeAccessChain(resultType, tmp2, indices);
		} else {
			// the pointer is stepped, or addressed as something it starts with: see logicalGEPPath
			auto path = logicalGEPPath(builder, inst);
			resultType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, path.storageClass, path.types.back(), 8));
			resID = path.indices.empty() ? path.root : builder.encodeAccessChain(resultType, path.root, path.indices);
		}
	} else {
		// Every buffer argument is a physical pointer; the other storage classes
		// (images, samplers, stage I/O) have no byte address to offset.
		throw ImpossibleResultID("getelementptr on a non-physical pointer (storage class "
			+ std::to_string(static_cast<uint32_t>(origType.pointerStorageClass)) + ") is unsupported");
	}

	builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
	builder.setResultType(resID, resultType);
	return resID;
}

// An opaque-pointer load or store may name the first scalar or element of an aggregate variable through the
// variable itself (offset zero). Steps the pointer into the first array element or structure member until
// it points at `wantedType` (the first scalar when that is ResultIDInvalid), or leaves it untouched when that is not
// reachable.
static Iridium::SPIRV::ResultID descendToFirstElement(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID pointer, Iridium::SPIRV::ResultID wantedType) {
	using namespace Iridium::SPIRV;
	auto pointerType = *builder.reverseLookupType(builder.lookupResultType(pointer));
	auto current = pointerType.targetType;
	std::vector<uint32_t> indices;
	while (current != wantedType) {
		auto type = *builder.reverseLookupType(current);
		if (wantedType == ResultIDInvalid && type.backingType != Type::BackingType::Array && type.backingType != Type::BackingType::Structure) {
			// no particular type wanted: stop at the first scalar
			wantedType = current;
			break;
		}
		if (type.backingType == Type::BackingType::Array) {
			current = type.targetType;
		} else if (type.backingType == Type::BackingType::Structure && !type.structureMembers.empty()) {
			current = type.structureMembers.at(0).id;
		} else {
			return pointer;
		}
		indices.push_back(builder.declareConstantScalar<int32_t>(0));
	}
	if (indices.empty()) {
		return pointer;
	}
	auto resultType = builder.declareType(Type(Type::PointerTag {}, pointerType.pointerStorageClass, wantedType, 8));
	auto access = builder.encodeAccessChain(resultType, pointer, indices);
	builder.setResultType(access, resultType);
	return access;
}

static Iridium::SPIRV::ResultID tryLoadLogicalReinterpreted(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID pointer, Iridium::SPIRV::ResultID declaredType, Iridium::SPIRV::ResultID wantedType) {
	using namespace Iridium::SPIRV;
	auto wantedInfo = builder.reverseLookupType(wantedType);
	if (!wantedInfo || wantedInfo->size == 0)
		return ResultIDInvalid;

	auto loaded = builder.encodeLoad(declaredType, pointer, 0);
	struct ScalarPiece { ResultID val; ResultID type; size_t size; };
	std::vector<ScalarPiece> pieces;
	size_t collectedBytes = 0;

	std::function<void(ResultID, ResultID)> collect = [&](ResultID val, ResultID valType) {
		if (collectedBytes >= wantedInfo->size)
			return;
		auto info = builder.reverseLookupType(valType);
		if (!info)
			return;
		if (info->backingType == Type::BackingType::Integer ||
			info->backingType == Type::BackingType::FloatingPoint ||
			info->backingType == Type::BackingType::Boolean) {
			pieces.push_back({ val, valType, info->size });
			collectedBytes += info->size;
		} else if (info->backingType == Type::BackingType::Vector) {
			auto elemInfo = builder.reverseLookupType(info->targetType);
			size_t elemSize = elemInfo ? elemInfo->size : 0;
			for (uint32_t k = 0; k < info->entryCount && collectedBytes < wantedInfo->size; ++k) {
				auto elem = builder.encodeCompositeExtract(info->targetType, val, { k });
				pieces.push_back({ elem, info->targetType, elemSize });
				collectedBytes += elemSize;
			}
		} else if (info->backingType == Type::BackingType::Array) {
			for (uint32_t k = 0; k < info->entryCount && collectedBytes < wantedInfo->size; ++k) {
				auto elem = builder.encodeCompositeExtract(info->targetType, val, { k });
				collect(elem, info->targetType);
			}
		} else if (info->backingType == Type::BackingType::Structure) {
			for (uint32_t k = 0; k < info->structureMembers.size() && collectedBytes < wantedInfo->size; ++k) {
				auto memberType = info->structureMembers[k].id;
				auto elem = builder.encodeCompositeExtract(memberType, val, { k });
				collect(elem, memberType);
			}
		}
	};

	collect(loaded, declaredType);
	if (pieces.empty())
		return ResultIDInvalid;

	if (wantedInfo->backingType == Type::BackingType::Vector) {
		auto targetElemType = wantedInfo->targetType;
		auto targetElemInfo = builder.reverseLookupType(targetElemType);
		if (!targetElemInfo)
			return ResultIDInvalid;
		std::vector<ResultID> components;
		for (uint32_t k = 0; k < wantedInfo->entryCount; ++k) {
			if (k < pieces.size()) {
				if (pieces[k].size != targetElemInfo->size)
					return ResultIDInvalid;
				ResultID comp = pieces[k].type == targetElemType ? pieces[k].val : builder.encodeBitcast(targetElemType, pieces[k].val);
				components.push_back(comp);
			} else {
				components.push_back(builder.declareNullValue(targetElemType));
			}
		}
		return builder.encodeOp(Opcode::CompositeConstruct, wantedType, components);
	}

	if (collectedBytes >= wantedInfo->size &&
		pieces[0].size == wantedInfo->size &&
		(wantedInfo->backingType == Type::BackingType::Integer ||
		 wantedInfo->backingType == Type::BackingType::FloatingPoint)) {
		return pieces[0].type == wantedType ? pieces[0].val : builder.encodeBitcast(wantedType, pieces[0].val);
	}

	return ResultIDInvalid;
}

// Reads a local or constant object of type `declaredType` through `pointer` as a value of type `wantedType`, byte for
// byte, as C++ code that reinterprets an object's storage sees it: the scalars of the object are laid out at their
// offsets (struct member offsets, array strides, packed vector lanes), and every scalar of the wanted value is
// assembled from the bytes at its own offset, as an unsigned integer that is then bitcast. The wanted value may not be
// larger than the object; padding bytes the object has no scalar in read as zero. A Vulkan logical pointer cannot be re-typed, so this is how a load that reinterprets such an
// object (a struct read as a vector, an array of bytes read as an integer, two halves read as one int) is translated.
// Returns ResultIDInvalid for objects or values with members that are not integers, floats or booleans.
static Iridium::SPIRV::ResultID loadLogicalBytes(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID pointer, Iridium::SPIRV::ResultID declaredType, Iridium::SPIRV::ResultID wantedType) {
	using namespace Iridium::SPIRV;
	struct Leaf { ResultID value; size_t offset; size_t bytes; };
	auto unsignedOf = [&](size_t bits) { return builder.declareType(Type(Type::IntegerTag {}, bits, false)); };
	auto isScalar = [](const Type& type) {
		return type.backingType == Type::BackingType::Integer || type.backingType == Type::BackingType::FloatingPoint
			|| type.backingType == Type::BackingType::Boolean;
	};
	auto validWidth = [](size_t bits) { return bits == 8 || bits == 16 || bits == 32 || bits == 64; };

	// checks the types first, so that nothing is emitted for a load this cannot translate
	std::function<bool(ResultID)> supported = [&](ResultID typeID) {
		auto type = builder.reverseLookupType(typeID);
		if (!type) {
			return false;
		}
		if (isScalar(*type)) {
			return type->backingType == Type::BackingType::Boolean || validWidth(type->scalarWidth);
		}
		if (type->backingType == Type::BackingType::Vector || type->backingType == Type::BackingType::Array || type->backingType == Type::BackingType::Matrix) {
			return type->entryCount > 0 && supported(type->targetType);
		}
		if (type->backingType == Type::BackingType::Structure) {
			return std::all_of(type->structureMembers.begin(), type->structureMembers.end(), [&](const Type::Member& member) { return supported(member.id); });
		}
		return false;
	};
	if (!supported(declaredType) || !supported(wantedType)) {
		return ResultIDInvalid;
	}
	// the pointer may be to an element of a larger object, whose bytes past the element this cannot read
	if (builder.reverseLookupType(wantedType)->size > builder.reverseLookupType(declaredType)->size) {
		return ResultIDInvalid;
	}

	// the bytes of the object, as unsigned integers at their offsets
	std::vector<Leaf> leaves;
	std::function<void(ResultID, ResultID, size_t)> flatten = [&](ResultID value, ResultID typeID, size_t offset) {
		auto type = *builder.reverseLookupType(typeID);
		if (type.backingType == Type::BackingType::Boolean) {
			auto u8 = unsignedOf(8);
			leaves.push_back({ builder.encodeOp(Opcode::Select, u8, { value, builder.declareConstantScalar<uint8_t>(1), builder.declareConstantScalar<uint8_t>(0) }), offset, 1 });
		} else if (isScalar(type)) {
			auto asUnsigned = unsignedOf(type.scalarWidth);
			leaves.push_back({ typeID == asUnsigned ? value : builder.encodeBitcast(asUnsigned, value), offset, type.scalarWidth / 8 });
		} else if (type.backingType == Type::BackingType::Structure) {
			for (uint32_t k = 0; k < type.structureMembers.size(); ++k) {
				const auto& member = type.structureMembers[k];
				flatten(builder.encodeCompositeExtract(member.id, value, { k }), member.id, offset + member.offset);
			}
		} else {
			auto element = *builder.reverseLookupType(type.targetType);
			// the lanes of a vector are packed; array elements and matrix columns are a whole allocation apart
			size_t stride = type.backingType == Type::BackingType::Vector ? element.size : allocationSize(element);
			for (uint32_t k = 0; k < type.entryCount; ++k) {
				flatten(builder.encodeCompositeExtract(type.targetType, value, { k }), type.targetType, offset + k * stride);
			}
		}
	};
	flatten(builder.encodeLoad(declaredType, pointer, 0), declaredType, 0);

	// one scalar of `bytes` bytes at `offset`, as an unsigned integer of that width
	auto bytesAt = [&](size_t offset, size_t bytes) {
		size_t accumulatorBits = bytes == 8 ? 64 : 32;
		auto accumulatorType = unsignedOf(accumulatorBits);
		ResultID accumulator = ResultIDInvalid;
		for (const auto& leaf: leaves) {
			size_t begin = std::max(offset, leaf.offset), end = std::min(offset + bytes, leaf.offset + leaf.bytes);
			if (begin >= end) {
				continue;
			}
			ResultID part = leaf.value;
			auto leafType = unsignedOf(leaf.bytes * 8);
			size_t dropLow = (begin - leaf.offset) * 8;
			if (leaf.bytes * 8 > accumulatorBits) {
				if (dropLow) {
					part = builder.encodeArithBinop(Opcode::ShiftRightLogical, leafType, part, builder.declareConstantScalar<uint32_t>(dropLow));
				}
				part = builder.encodeOp(Opcode::UConvert, accumulatorType, { part });
			} else {
				if (leaf.bytes * 8 < accumulatorBits) {
					part = builder.encodeOp(Opcode::UConvert, accumulatorType, { part });
				}
				if (dropLow) {
					part = builder.encodeArithBinop(Opcode::ShiftRightLogical, accumulatorType, part, builder.declareConstantScalar<uint32_t>(dropLow));
				}
			}
			if (size_t raise = (begin - offset) * 8) {
				part = builder.encodeArithBinop(Opcode::ShiftLeftLogical, accumulatorType, part, builder.declareConstantScalar<uint32_t>(raise));
			}
			accumulator = accumulator == ResultIDInvalid ? part : builder.encodeArithBinop(Opcode::BitwiseOr, accumulatorType, accumulator, part);
		}
		if (accumulator == ResultIDInvalid) {
			accumulator = builder.declareNullValue(accumulatorType);
		}
		return bytes * 8 < accumulatorBits ? builder.encodeOp(Opcode::UConvert, unsignedOf(bytes * 8), { accumulator }) : accumulator;
	};

	std::function<ResultID(ResultID, size_t)> assemble = [&](ResultID typeID, size_t offset) -> ResultID {
		auto type = *builder.reverseLookupType(typeID);
		if (type.backingType == Type::BackingType::Boolean) {
			auto u8 = unsignedOf(8);
			return builder.encodeOp(Opcode::INotEqual, typeID, { bytesAt(offset, 1), builder.declareNullValue(u8) });
		}
		if (isScalar(type)) {
			auto bits = bytesAt(offset, type.scalarWidth / 8);
			return typeID == unsignedOf(type.scalarWidth) ? bits : builder.encodeBitcast(typeID, bits);
		}
		std::vector<uint32_t> parts;
		if (type.backingType == Type::BackingType::Structure) {
			for (const auto& member: type.structureMembers) {
				parts.push_back(assemble(member.id, offset + member.offset));
			}
		} else {
			auto element = *builder.reverseLookupType(type.targetType);
			size_t stride = type.backingType == Type::BackingType::Vector ? element.size : allocationSize(element);
			for (uint32_t k = 0; k < type.entryCount; ++k) {
				parts.push_back(assemble(type.targetType, offset + k * stride));
			}
		}
		return builder.encodeOp(Opcode::CompositeConstruct, typeID, parts);
	};
	return assemble(wantedType, 0);
}

static bool tryStoreLogicalReinterpreted(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID pointer, Iridium::SPIRV::ResultID declaredType, Iridium::SPIRV::StorageClass storageClass, Iridium::SPIRV::ResultID val, Iridium::SPIRV::ResultID valType) {
	using namespace Iridium::SPIRV;
	auto valInfo = builder.reverseLookupType(valType);
	auto declInfo = builder.reverseLookupType(declaredType);
	if (!valInfo || !declInfo)
		return false;

	if (valInfo->size == declInfo->size &&
		(valInfo->backingType == Type::BackingType::Integer || valInfo->backingType == Type::BackingType::FloatingPoint || valInfo->backingType == Type::BackingType::Vector) &&
		(declInfo->backingType == Type::BackingType::Integer || declInfo->backingType == Type::BackingType::FloatingPoint || declInfo->backingType == Type::BackingType::Vector)) {
		auto casted = builder.encodeBitcast(declaredType, val);
		builder.encodeStore(pointer, casted, 0);
		return true;
	}

	struct ScalarPiece { ResultID val; ResultID type; size_t size; };
	std::vector<ScalarPiece> srcPieces;
	if (valInfo->backingType == Type::BackingType::Integer ||
		valInfo->backingType == Type::BackingType::FloatingPoint ||
		valInfo->backingType == Type::BackingType::Boolean) {
		srcPieces.push_back({ val, valType, valInfo->size });
	} else if (valInfo->backingType == Type::BackingType::Vector) {
		auto elemInfo = builder.reverseLookupType(valInfo->targetType);
		size_t elemSize = elemInfo ? elemInfo->size : 0;
		for (uint32_t k = 0; k < valInfo->entryCount; ++k) {
			auto elem = builder.encodeCompositeExtract(valInfo->targetType, val, { k });
			srcPieces.push_back({ elem, valInfo->targetType, elemSize });
		}
	} else {
		return false;
	}

	struct DestSlot { std::vector<uint32_t> indices; ResultID type; size_t size; };
	std::vector<DestSlot> dstSlots;
	size_t dstBytes = 0;
	std::vector<uint32_t> path;
	std::function<void(ResultID)> collectDst = [&](ResultID curType) {
		if (dstBytes >= valInfo->size)
			return;
		auto info = builder.reverseLookupType(curType);
		if (!info)
			return;
		if (info->backingType == Type::BackingType::Integer ||
			info->backingType == Type::BackingType::FloatingPoint ||
			info->backingType == Type::BackingType::Boolean) {
			dstSlots.push_back({ path, curType, info->size });
			dstBytes += info->size;
		} else if (info->backingType == Type::BackingType::Vector) {
			auto elemInfo = builder.reverseLookupType(info->targetType);
			size_t elemSize = elemInfo ? elemInfo->size : 0;
			for (uint32_t k = 0; k < info->entryCount && dstBytes < valInfo->size; ++k) {
				path.push_back(k);
				dstSlots.push_back({ path, info->targetType, elemSize });
				path.pop_back();
				dstBytes += elemSize;
			}
		} else if (info->backingType == Type::BackingType::Array) {
			for (uint32_t k = 0; k < info->entryCount && dstBytes < valInfo->size; ++k) {
				path.push_back(k);
				collectDst(info->targetType);
				path.pop_back();
			}
		} else if (info->backingType == Type::BackingType::Structure) {
			for (uint32_t k = 0; k < info->structureMembers.size() && dstBytes < valInfo->size; ++k) {
				path.push_back(k);
				collectDst(info->structureMembers[k].id);
				path.pop_back();
			}
		}
	};
	collectDst(declaredType);

	if (dstSlots.empty() || srcPieces.size() < dstSlots.size())
		return false;

	for (size_t k = 0; k < dstSlots.size(); ++k) {
		if (srcPieces[k].size != dstSlots[k].size)
			return false;
	}

	for (size_t k = 0; k < dstSlots.size(); ++k) {
		ResultID dstPtr = pointer;
		if (!dstSlots[k].indices.empty()) {
			std::vector<ResultID> idxIDs;
			for (uint32_t idx : dstSlots[k].indices)
				idxIDs.push_back(builder.declareConstantScalar<int32_t>(idx));
			auto ptrType = builder.declareType(Type(Type::PointerTag {}, storageClass, dstSlots[k].type, 8));
			dstPtr = builder.encodeAccessChain(ptrType, pointer, idxIDs);
			builder.setResultType(dstPtr, ptrType);
		}
		ResultID v = srcPieces[k].type == dstSlots[k].type ? srcPieces[k].val : builder.encodeBitcast(dstSlots[k].type, srcPieces[k].val);
		builder.encodeStore(dstPtr, v, 0);
	}
	return true;
}

// The SPIR-V memory semantics of a barrier or fence that orders the memory the AIR flags (mem_flags) name: acquire and
// release of uniform (device 1), workgroup (threadgroup 2) and image (texture 4) memory. Vulkan doesn't allow ordering
// without such a memory class, so the semantics are none (0) when there is none, e.g. for an execution barrier.
static uint32_t barrierSemantics(uint64_t memFlags) {
	// AcquireRelease 0x8, UniformMemory 0x40, WorkgroupMemory 0x100, ImageMemory 0x800
	uint32_t storage = ((memFlags & 1) ? 0x40 : 0) | ((memFlags & (2 | 8)) ? 0x100 : 0) | ((memFlags & 4) ? 0x800 : 0);
	return storage ? 0x8 | storage : 0;
}

// Translates the AIR atomic functions of 32-bit and 64-bit integers and of 32-bit floats,
// air.atomic.<global|local>.<operation>[.<s|u>].<i32|i64|f32>, whose arguments are the pointer, the value (not for a load), the memory order, the scope and a volatile flag. Returns
// false when `name` is not one of them. The order is relaxed unless the module asks for more. The functions that update
// memory return the value that was there before, except the 64-bit minimum and maximum, which return nothing.
static bool translateAirAtomic(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID resultType, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	constexpr std::string_view prefix = "air.atomic.";
	if (name.substr(0, prefix.size()) != prefix) {
		return false;
	}

	// <global|local>.<operation>[.<s|u>].i32
	std::vector<std::string_view> parts;
	for (auto rest = name.substr(prefix.size()); !rest.empty();) {
		auto dot = rest.find('.');
		parts.push_back(rest.substr(0, dot));
		rest = dot == rest.npos ? std::string_view() : rest.substr(dot + 1);
	}
	if (parts.size() < 3 || parts.size() > 4 || (parts.back() != "i32" && parts.back() != "i64" && parts.back() != "f32") || (parts[0] != "global" && parts[0] != "local")) {
		throw ImpossibleResultID("unsupported atomic function " + std::string(name));
	}
	unsigned width = parts.back() == "i64" ? 64 : 32;
	bool isFloat = parts.back() == "f32";
	if (width == 64) {
		builder.requireCapability(Capability::Int64);
		builder.requireCapability(Capability::Int64Atomics);
	}
	auto operation = parts[1];
	bool isSigned = parts.size() == 4 && parts[2] == "s";
	bool store = operation == "store";
	bool load = operation == "load";
	bool compareExchange = operation == "cmpxchg";

	// the last operand of a call is the callee
	unsigned arguments = DynamicLLVM::LLVMGetNumOperands(inst) - 1;
	// compare-and-exchange takes the address of the expected value too, and an order for each outcome
	unsigned valueArguments = load ? 0 : (compareExchange ? 2 : 1);
	if (arguments < 3 + valueArguments + (compareExchange ? 1 : 0)) {
		throw ImpossibleResultID("atomic function " + std::string(name) + " has too few arguments");
	}
	auto constantArgument = [&](unsigned i) -> uint64_t {
		auto value = DynamicLLVM::LLVMGetOperand(inst, i);
		if (!DynamicLLVM::LLVMIsAConstantInt(value)) {
			throw ImpossibleResultID("atomic function " + std::string(name) + " with a non-constant order or scope");
		}
		return DynamicLLVM::LLVMConstIntGetZExtValue(value);
	};
	uint32_t order = constantArgument(1 + valueArguments);
	uint32_t failureOrder = compareExchange ? constantArgument(2 + valueArguments) : 0;
	// the scope the module names (1 for threadgroup memory, 2 for device memory) decides the SPIR-V scope
	uint32_t scope = parts[0] == "local" ? 2 : 1;
	// SPIR-V does not permit release on loads or acquire on stores.
	uint32_t semantics = order == 0 ? 0 : load ? 0x2 : store ? 0x4 : 0x8;

	auto pointer = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
	auto pointerInfo = builder.reverseLookupType(builder.lookupResultType(pointer));
	if (!pointerInfo || pointerInfo->backingType != Type::BackingType::Pointer) {
		throw ImpossibleResultID("atomic function on something that is not a pointer");
	}
	auto storageClass = pointerInfo->pointerStorageClass;
	auto integerType = isFloat ? builder.declareType(Type(Type::FloatTag {}, 32)) : builder.declareType(Type(Type::IntegerTag {}, width, true));
	if (isLogicalStorageClass(storageClass)) {
		pointer = descendToFirstElement(builder, pointer, ResultIDInvalid);
	} else if (pointerInfo->targetType != integerType) {
		// a physical pointer: view the memory as the integer the function works on
		auto integerPointer = builder.declareType(Type(Type::PointerTag {}, storageClass, integerType, 8));
		auto casted = builder.encodeBitcast(integerPointer, pointer);
		builder.setResultType(casted, integerPointer);
		pointer = casted;
	}
	// a threadgroup variable keeps the type it was declared with; values are cast to it
	auto memoryType = builder.reverseLookupType(builder.lookupResultType(pointer))->targetType;
	auto memoryInfo = *builder.reverseLookupType(memoryType);
	if (memoryInfo.backingType != (isFloat ? Type::BackingType::FloatingPoint : Type::BackingType::Integer) || memoryInfo.scalarWidth != width) {
		throw ImpossibleResultID("atomic function on memory that is not a " + std::to_string(width) + (isFloat ? "-bit float" : "-bit integer"));
	}
	auto asMemoryType = [&](ResultID value) {
		return builder.lookupResultType(value) == memoryType ? value : builder.encodeBitcast(memoryType, value);
	};

	auto scopeID = builder.memoryScope(scope);
	const uint32_t memory = parts[0] == "local" ? 0x100 : 0x40; // WorkgroupMemory or UniformMemory
	auto scopedSemantics = [&](uint32_t flags) {
		const auto lowered = builder.memorySemantics(flags);
		return builder.declareConstantScalar<uint32_t>(lowered == flags ? flags : lowered | memory);
	};
	auto semanticsID = scopedSemantics(semantics);

	if (load) {
		auto value = builder.encodeOp(Opcode::AtomicLoad, memoryType, { pointer, scopeID, semanticsID });
		resID = builder.lookupResultType(value) == resultType ? value : builder.encodeBitcast(resultType, value);
		return true;
	}

	if (compareExchange) {
		if (isFloat) {
			throw ImpossibleResultID("compare-and-exchange of floats is unsupported");
		}
		// (pointer, pointer to the expected value, desired value, success order, failure order, ...): the value found in
		// memory is also written to the expected value (on a success it equals it already)
		auto expectedPointer = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1));
		auto expectedInfo = builder.reverseLookupType(builder.lookupResultType(expectedPointer));
		if (!expectedInfo || expectedInfo->backingType != Type::BackingType::Pointer || !isLogicalStorageClass(expectedInfo->pointerStorageClass)) {
			throw ImpossibleResultID("compare-and-exchange with an expected value that is not a local variable");
		}
		expectedPointer = descendToFirstElement(builder, expectedPointer, ResultIDInvalid);
		auto expectedType = builder.reverseLookupType(builder.lookupResultType(expectedPointer))->targetType;
		auto expected = asMemoryType(builder.encodeLoad(expectedType, expectedPointer));
		auto desired = asMemoryType(llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 2)));
		uint32_t failureSemantics = failureOrder == 0 ? 0 : 0x2;
		auto old = builder.encodeOp(Opcode::AtomicCompareExchange, memoryType, { pointer, scopeID, semanticsID, scopedSemantics(failureSemantics), desired, expected });
		builder.encodeStore(expectedPointer, builder.lookupResultType(old) == expectedType ? old : builder.encodeBitcast(expectedType, old));
		// the call returns the value that was in memory; the module compares it with the expected value itself
		resID = builder.lookupResultType(old) == resultType ? old : builder.encodeBitcast(resultType, old);
		return true;
	}

	auto value = asMemoryType(llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1)));
	if (store) {
		builder.encodeOpWithoutResult(Opcode::AtomicStore, { pointer, scopeID, semanticsID, value });
		return true;
	}

	Opcode opcode;
	if (isFloat && operation != "xchg" && operation != "add" && operation != "sub") {
		throw ImpossibleResultID("unsupported atomic function " + std::string(name));
	}
	if (operation == "xchg") {
		opcode = Opcode::AtomicExchange;
	} else if (isFloat) {
		// there is no float subtraction: add the negated value
		builder.requireExtension("SPV_EXT_shader_atomic_float_add");
		builder.requireCapability(Capability::AtomicFloat32AddEXT);
		if (operation == "sub") {
			value = builder.encodeOp(Opcode::FNegate, memoryType, { value });
		}
		opcode = Opcode::AtomicFAddEXT;
	} else if (operation == "add") {
		opcode = Opcode::AtomicIAdd;
	} else if (operation == "sub") {
		opcode = Opcode::AtomicISub;
	} else if (operation == "min") {
		opcode = isSigned ? Opcode::AtomicSMin : Opcode::AtomicUMin;
	} else if (operation == "max") {
		opcode = isSigned ? Opcode::AtomicSMax : Opcode::AtomicUMax;
	} else if (operation == "and") {
		opcode = Opcode::AtomicAnd;
	} else if (operation == "or") {
		opcode = Opcode::AtomicOr;
	} else if (operation == "xor") {
		opcode = Opcode::AtomicXor;
	} else {
		throw ImpossibleResultID("unsupported atomic function " + std::string(name));
	}
	auto old = builder.encodeOp(opcode, memoryType, { pointer, scopeID, semanticsID, value });
	// a call that returns nothing has no use for the old value
	if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(inst)) != LLVMVoidTypeKind) {
		resID = builder.lookupResultType(old) == resultType ? old : builder.encodeBitcast(resultType, old);
	}
	return true;
}

static Iridium::SPIRV::ResultID integerTypeWithSign(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, bool isSigned);
static Iridium::SPIRV::ResultID floatConstantOfType(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, double value);

// Translates the AIR simdgroup functions, air.simd_<operation>[.<s|u>].<type>, which work on the threads of a
// subgroup that execute together: reductions, prefix scans, broadcasts, shuffles, votes and ballots (the 64-bit mask
// of the active threads or of those whose predicate holds). Returns false when `name` is not one of them. SIMD-group
// reductions and scans support 32-bit integers and floats; broadcasts and shuffles also support narrow types.
// Also translates the shuffles, the ballot and the votes of the quad-group functions, air.quad_<operation>[.<s|u>].<type>,
// which work on the groups of four consecutive lanes of a subgroup. `subgroupInput(builtin)` loads one of the 32-bit
// built-ins of the subgroup.
// The value functions of simdgroup matrices (see lowerSimdgroupMatrixMemory): a matrix filled with one value
// (init_filled), one with a value on its diagonal and zeros elsewhere (init_diag), the product of two matrices plus a
// third (multiply_accumulate, a * b + c), and the elements one thread holds, MSL's thread_elements(): thread l holds
// elements 2l and 2l + 1. `laneInput()` loads the thread's index in its simdgroup.
template <typename LaneInput>
static Iridium::SPIRV::ResultID translateSimdgroupMatrix(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, LaneInput&& laneInput) {
	using namespace Iridium::SPIRV;
	auto operand = [&](unsigned index) { return llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, index)); };
	if (name.rfind(simdgroupMatrixThreadElement, 0) == 0) {
		auto matrix = operand(0);
		auto matrixType = builder.lookupResultType(matrix);
		auto u32Type = builder.declareType(Type(Type::IntegerTag {}, 32, false));
		auto index = builder.encodeOp(Opcode::UConvert, u32Type, { builder.encodeBitcast(builder.declareType(Type(Type::IntegerTag {}, 64, false)), operand(1)) });
		auto element = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type,
			builder.encodeArithBinop(Opcode::IAdd, u32Type, builder.encodeArithBinop(Opcode::IMul, u32Type, laneInput(), builder.declareConstantScalar<uint32_t>(2)), index),
			builder.declareConstantScalar<uint32_t>(simdgroupMatrixElements - 1));
		auto variable = builder.addFunctionVariable(builder.declareType(Type(Type::PointerTag {}, StorageClass::Function, matrixType, 8)));
		builder.encodeStore(variable, matrix, 0);
		auto elementPointer = builder.encodeAccessChain(builder.declareType(Type(Type::PointerTag {}, StorageClass::Function, type, 8)), variable, { element });
		return builder.encodeLoad(type, elementPointer);
	}
	auto info = *builder.reverseLookupType(type);
	if (info.backingType != Type::BackingType::Array || info.entryCount != simdgroupMatrixElements) {
		throw ImpossibleResultID(std::string(name) + " does not make an 8x8 matrix");
	}
	auto elementType = info.targetType;
	if (name.rfind("air.simdgroup_matrix_8x8_init_filled.", 0) == 0 || name.rfind("air.simdgroup_matrix_8x8_init_diag.", 0) == 0) {
		bool diagonal = name.rfind("air.simdgroup_matrix_8x8_init_diag.", 0) == 0;
		auto value = operand(0);
		auto zero = builder.declareNullValue(elementType);
		std::vector<uint32_t> elements;
		for (unsigned i = 0; i < simdgroupMatrixElements; ++i) {
			elements.push_back(!diagonal || i / 8 == i % 8 ? value : zero);
		}
		return builder.encodeOp(Opcode::CompositeConstruct, type, elements);
	}
	if (name.rfind("air.simdgroup_matrix_8x8_multiply_accumulate.", 0) == 0) {
		std::vector<ResultID> a, b, c;
		for (unsigned i = 0; i < simdgroupMatrixElements; ++i) {
			a.push_back(builder.encodeCompositeExtract(elementType, operand(0), { i }));
			b.push_back(builder.encodeCompositeExtract(elementType, operand(1), { i }));
			c.push_back(builder.encodeCompositeExtract(elementType, operand(2), { i }));
		}
		std::vector<uint32_t> elements;
		for (unsigned row = 0; row < 8; ++row) {
			for (unsigned column = 0; column < 8; ++column) {
				auto sum = c[row * 8 + column];
				for (unsigned k = 0; k < 8; ++k) {
					sum = builder.encodeGLSLOp(GLSLOpcode::Fma, elementType, { a[row * 8 + k], b[k * 8 + column], sum });
				}
				elements.push_back(sum);
			}
		}
		return builder.encodeOp(Opcode::CompositeConstruct, type, elements);
	}
	throw ImpossibleResultID("unsupported simdgroup matrix function " + std::string(name));
}

template <typename SubgroupInput>
static bool translateAirSimd(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID resultType, Iridium::FunctionType stage, bool mayDiscard, bool entryBlock, SubgroupInput&& subgroupInput, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	constexpr std::string_view prefix = "air.simd_";
	constexpr std::string_view quadPrefix = "air.quad_";
	bool quad = name.substr(0, quadPrefix.size()) == quadPrefix;
	if (!quad && name.substr(0, prefix.size()) != prefix) {
		return false;
	}

	// <operation>[.<s|u>].<type>
	std::vector<std::string_view> parts;
	for (auto rest = name.substr(quad ? quadPrefix.size() : prefix.size()); !rest.empty();) {
		auto dot = rest.find('.');
		parts.push_back(rest.substr(0, dot));
		rest = dot == rest.npos ? std::string_view() : rest.substr(dot + 1);
	}
	if (parts.empty() || parts.size() > 3) {
		throw ImpossibleResultID("unsupported simdgroup function " + std::string(name));
	}
	auto operation = parts[0];
	bool isSigned = parts.size() == 3 && parts[1] == "s";
	auto typeName = parts.size() > 1 ? parts.back() : std::string_view();
	// a vector type is v<count><element type> (v4f32); the operations work on each component
	unsigned componentCount = 1;
	if (typeName.size() > 2 && typeName[0] == 'v' && typeName[1] >= '2' && typeName[1] <= '4') {
		componentCount = typeName[1] - '0';
		typeName = typeName.substr(2);
	}
	bool isFloat = typeName == "f16" || typeName == "f32";
	// broadcasts and shuffles only move values, so narrower ones are moved as 32-bit integers, which every
	// device can shuffle (8 and 16-bit types need shaderSubgroupExtendedTypes)
	bool narrow = typeName == "i8" || typeName == "i16" || typeName == "f16";
	// the same shape as the call's type, with components of `type`
	auto shaped = [&](ResultID type) {
		return componentCount == 1 ? type : builder.declareType(Type(Type::VectorTag {}, componentCount, type));
	};

	// the last operand of a call is the callee
	unsigned arguments = DynamicLLVM::LLVMGetNumOperands(inst) - 1;
	auto argument = [&](unsigned i) {
		if (i >= arguments) {
			throw ImpossibleResultID("simdgroup function " + std::string(name) + " has too few arguments");
		}
		return llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, i));
	};
	auto scopeID = builder.declareConstantScalar<uint32_t>(3);
	auto u32Type = builder.declareType(Type(Type::IntegerTag {}, 32, false));
	bool movesValues = operation.substr(0, 9) == "broadcast" || operation.substr(0, 7) == "shuffle";
	// Value-moving operations use a portable 32-bit carrier. Arithmetic keeps its element type.
	auto operationType = narrow && movesValues ? shaped(u32Type) : resultType;
	auto typed = [&](unsigned i) {
		auto id = argument(i);
		if (narrow && movesValues) {
			if (typeName == "f16") {
				id = builder.encodeBitcast(shaped(builder.declareType(Type(Type::IntegerTag {}, 16, false))), id);
			}
			return builder.encodeUConvert(operationType, id);
		}
		return builder.lookupResultType(id) == resultType ? id : builder.encodeBitcast(resultType, id);
	};
	// a result in operationType, in the type the call returns
	auto untyped = [&](ResultID id) {
		if (!narrow || !movesValues) {
			return id;
		}
		auto width = typeName == "i8" ? 8 : 16;
		return builder.encodeBitcast(resultType, builder.encodeUConvert(shaped(builder.declareType(Type(Type::IntegerTag {}, width, false))), id));
	};
	// the lane operand is a 16-bit integer
	auto lane = [&](unsigned i) {
		auto id = argument(i);
		auto type = builder.reverseLookupType(builder.lookupResultType(id));
		return type && type->backingType == Type::BackingType::Integer && type->scalarWidth == 32 ? id : builder.encodeUConvert(u32Type, id);
	};
	auto boolType = builder.declareType(Type(Type::BooleanTag {}));
	auto u32 = [&](uint32_t value) { return builder.declareConstantScalar<uint32_t>(value); };
	auto quadBits = [&](ResultID predicate) {
		builder.requireCapability(Capability::GroupNonUniformBallot);
		auto words = builder.declareType(Type(Type::VectorTag {}, 4, u32Type));
		auto ballot = builder.encodeOp(Opcode::GroupNonUniformBallot, words, { scopeID, predicate });
		auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
		auto word = builder.encodeVectorExtractDynamic(u32Type, ballot,
			builder.encodeArithBinop(Opcode::ShiftRightLogical, u32Type, self, u32(5)));
		auto offset = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, u32(28));
		return builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type,
			builder.encodeArithBinop(Opcode::ShiftRightLogical, u32Type, word, offset), u32(15));
	};
	// for the lanes in groups of `width` lanes, a power of two: the lane `delta` lanes down (or up) in the caller's
	// group, wrapping around, and whether it is in the group without wrapping around
	auto withinGroup = [&](ResultID width, ResultID delta, bool down) {
		auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
		auto mask = builder.encodeArithBinop(Opcode::ISub, u32Type, width, u32(1));
		auto position = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, mask);
		auto moved = builder.encodeArithBinop(down ? Opcode::IAdd : Opcode::ISub, u32Type, position, delta);
		auto source = builder.encodeArithBinop(Opcode::IAdd, u32Type, builder.encodeArithBinop(Opcode::ISub, u32Type, self, position), builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, moved, mask));
		auto inside = down ? builder.encodeOp(Opcode::ULessThan, boolType, { moved, width }) : builder.encodeOp(Opcode::UGreaterThanEqual, boolType, { position, delta });
		return std::make_pair(source, inside);
	};
	if (operation == "is_helper_thread") {
		if (stage != Iridium::FunctionType::Fragment) {
			resID = builder.declareConstantScalar<bool>(false);
			return true;
		}
		if (!mayDiscard) {
			resID = subgroupInput(BuiltinID::HelperInvocation);
			return true;
		}
		builder.requireExtension("SPV_EXT_demote_to_helper_invocation");
		builder.requireCapability(Capability::DemoteToHelperInvocationEXT);
		resID = builder.encodeOp(Opcode::IsHelperInvocationEXT, resultType, {});
		return true;
	}

	if (quad && operation == "ballot") {
		auto bits = quadBits(argument(0));
		resID = builder.encodeUConvert(resultType, bits);
		return true;
	}
	if (operation == "vote_all" || operation == "vote_any") {
		// a mask as simd_ballot and quad_ballot return, of 64 and 16 bits: all() holds when the bits of all lanes of the
		// group are set, any() when the bit of one of them is, whatever the bits past them are
		auto mask = argument(0);
		ResultID maskType, lanes;
		if (quad) {
			maskType = u32Type;
			mask = builder.encodeUConvert(u32Type, mask);
			lanes = u32(15);
		} else {
			maskType = builder.declareType(Type(Type::IntegerTag {}, 64, false));
			mask = builder.encodeBitcast(maskType, mask);
			auto width = builder.encodeGLSLOp(GLSLOpcode::UMin, u32Type, { subgroupInput(BuiltinID::SubgroupSize), u32(64) });
			lanes = builder.encodeArithBinop(Opcode::ShiftRightLogical, maskType, builder.declareConstantScalar<uint64_t>(~0ull), builder.encodeArithBinop(Opcode::ISub, u32Type, u32(64), width));
		}
		mask = builder.encodeArithBinop(Opcode::BitwiseAnd, maskType, mask, lanes);
		resID = operation == "vote_all"
			? builder.encodeOp(Opcode::IEqual, resultType, { mask, lanes })
			: builder.encodeOp(Opcode::INotEqual, resultType, { mask, builder.declareNullValue(maskType) });
		return true;
	}

	bool quadShuffle = operation == "shuffle" || operation == "shuffle_xor" || operation == "shuffle_down" || operation == "shuffle_up";

	if (operation == "all" || operation == "any") {
		if (quad) {
			auto active = quadBits(builder.declareConstantScalar<bool>(true));
			auto votes = quadBits(argument(0));
			resID = operation == "all"
				? builder.encodeOp(Opcode::IEqual, resultType, { votes, active })
				: builder.encodeOp(Opcode::INotEqual, resultType, { votes, u32(0) });
			return true;
		}
		builder.requireCapability(Capability::GroupNonUniformVote);
		resID = builder.encodeOp(operation == "all" ? Opcode::GroupNonUniformAll : Opcode::GroupNonUniformAny, resultType, { scopeID, argument(0) });
		return true;
	}

	if (operation == "ballot" || operation == "active_threads_mask") {
		if (quad) {
			auto bits = quadBits(operation == "ballot" ? argument(0) : builder.declareConstantScalar<bool>(true));
			resID = builder.lookupResultType(bits) == resultType ? bits : builder.encodeUConvert(resultType, bits);
			return true;
		}
		builder.requireCapability(Capability::GroupNonUniformBallot);
		auto predicate = operation == "ballot" ? argument(0) : builder.declareConstantScalar<bool>(true);
		auto words = builder.declareType(Type(Type::VectorTag {}, 4, u32Type));
		auto ballot = builder.encodeOp(Opcode::GroupNonUniformBallot, words, { scopeID, predicate });
		// the first two words are the 64 lanes the mask holds
		auto low = builder.encodeUConvert(resultType, builder.encodeCompositeExtract(u32Type, ballot, { 0 }));
		auto high = builder.encodeUConvert(resultType, builder.encodeCompositeExtract(u32Type, ballot, { 1 }));
		high = builder.encodeArithBinop(Opcode::ShiftLeftLogical, resultType, high, builder.declareConstantScalar<uint32_t>(32));
		resID = builder.encodeArithBinop(Opcode::BitwiseOr, resultType, low, high);
		return true;
	}

	if (operation == "is_first") {
		if (quad) {
			auto active = quadBits(builder.declareConstantScalar<bool>(true));
			auto first = builder.encodeGLSLOp(GLSLOpcode::FindILsb, u32Type, { active });
			auto position = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type,
				subgroupInput(BuiltinID::SubgroupLocalInvocationId), u32(3));
			resID = builder.encodeOp(Opcode::IEqual, resultType, { position, first });
			return true;
		}
		// whether the thread is the first active one of the simdgroup, the one OpGroupNonUniformElect elects
		builder.requireCapability(Capability::GroupNonUniform);
		resID = builder.encodeOp(Opcode::GroupNonUniformElect, resultType, { scopeID });
		return true;
	}

	if (typeName != "i32" && typeName != "f32" && !narrow) {
		throw ImpossibleResultID("unsupported simdgroup function " + std::string(name));
	}

	if (quad && operation == "shuffle" && stage == Iridium::FunctionType::Fragment) {
		builder.requireCapability(Capability::GroupNonUniformQuad);
		auto value = typed(0);
		auto broadcast = [&](uint32_t laneIndex) {
			return builder.encodeOp(Opcode::GroupNonUniformQuadBroadcast, operationType, { scopeID, value, u32(laneIndex) });
		};
		auto source = lane(1);
		auto sourceOperand = DynamicLLVM::LLVMGetOperand(inst, 1);
		if (DynamicLLVM::LLVMIsAConstantInt(sourceOperand)) {
			resID = untyped(broadcast(DynamicLLVM::LLVMConstIntGetZExtValue(sourceOperand) & 3));
		} else {
			// Metal permits a different source in each invocation. Vulkan's broadcast index must be quad-uniform.
			source = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, source, u32(3));
			auto result = broadcast(0);
			for (uint32_t i = 1; i < 4; ++i) {
				auto selectLane = builder.encodeOp(Opcode::IEqual, boolType, { source, u32(i) });
				result = builder.encodeOp(Opcode::Select, operationType, { selectLane, broadcast(i), result });
			}
			resID = untyped(result);
		}
		return true;
	}
	if (quad && quadShuffle) {
		// the lane operand is the lane in the quad-group, or the distance or mask within it
		builder.requireCapability(Capability::GroupNonUniformShuffle);
		auto value = typed(0);
		auto argumentLane = lane(1);
		if (operation == "shuffle") {
			auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
			auto source = builder.encodeArithBinop(Opcode::BitwiseOr, u32Type, builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, u32(~3u)), builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, argumentLane, u32(3)));
			resID = builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, value, source });
		} else if (operation == "shuffle_xor") {
			resID = builder.encodeOp(Opcode::GroupNonUniformShuffleXor, operationType, { scopeID, value, builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, argumentLane, u32(3)) });
		} else {
			// the lanes with no lane delta lanes down (or up) in the quad-group keep their value
			auto [source, inside] = withinGroup(u32(4), argumentLane, operation == "shuffle_down");
			resID = builder.encodeOp(Opcode::Select, operationType, { inside, builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, value, source }), value });
		}
		resID = untyped(resID);
		return true;
	}
	if (operation == "shuffle_rotate_down" || operation == "shuffle_rotate_up") {
		builder.requireCapability(Capability::GroupNonUniformShuffle);
		auto width = quad ? u32(4) : subgroupInput(BuiltinID::SubgroupSize);
		auto [source, inside] = withinGroup(width, lane(1), operation == "shuffle_rotate_down");
		(void)inside;
		auto value = typed(0);
		if (!quad && stage == Iridium::FunctionType::Kernel) {
			builder.requireCapability(Capability::GroupNonUniformBallot);
			auto words = builder.declareType(Type(Type::VectorTag {}, 4, u32Type));
			auto ballot = builder.encodeOp(Opcode::GroupNonUniformBallot, words,
				{ scopeID, builder.declareConstantScalar<bool>(true) });
			auto active = builder.encodeOp(Opcode::GroupNonUniformBallotBitExtract, boolType, { scopeID, ballot, source });
			// MSL gives no value for an inactive source lane, and Vulkan leaves it undefined. Keep the caller's value there.
			// Test: simd-rotate with a partial final subgroup.
			source = builder.encodeOp(Opcode::Select, u32Type,
				{ active, source, subgroupInput(BuiltinID::SubgroupLocalInvocationId) });
		}
		resID = untyped(builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, value, source }));
		return true;
	}

	// reductions and scans: the operation, and the group operation (reduce 0, inclusive scan 1, exclusive scan 2)
	uint32_t groupOperation = 0;
	std::string_view arithmetic = operation;
	if (operation.substr(0, 17) == "prefix_inclusive_") {
		groupOperation = 1;
		arithmetic = operation.substr(17);
	} else if (operation.substr(0, 17) == "prefix_exclusive_") {
		groupOperation = 2;
		arithmetic = operation.substr(17);
	}
	Opcode opcode;
	bool known = true;
	if (arithmetic == "sum") {
		opcode = isFloat ? Opcode::GroupNonUniformFAdd : Opcode::GroupNonUniformIAdd;
	} else if (arithmetic == "product") {
		opcode = isFloat ? Opcode::GroupNonUniformFMul : Opcode::GroupNonUniformIMul;
	} else if (arithmetic == "min") {
		opcode = isFloat ? Opcode::GroupNonUniformFMin : (isSigned ? Opcode::GroupNonUniformSMin : Opcode::GroupNonUniformUMin);
	} else if (arithmetic == "max") {
		opcode = isFloat ? Opcode::GroupNonUniformFMax : (isSigned ? Opcode::GroupNonUniformSMax : Opcode::GroupNonUniformUMax);
	} else if (!isFloat && arithmetic == "and") {
		opcode = Opcode::GroupNonUniformBitwiseAnd;
	} else if (!isFloat && arithmetic == "or") {
		opcode = Opcode::GroupNonUniformBitwiseOr;
	} else if (!isFloat && arithmetic == "xor") {
		opcode = Opcode::GroupNonUniformBitwiseXor;
	} else {
		known = false;
		opcode = Opcode::GroupNonUniformIAdd;
	}
	if (quad && groupOperation != 0 && (arithmetic == "sum" || arithmetic == "product")) {
		builder.requireCapability(Capability::GroupNonUniformBallot);
		builder.requireCapability(Capability::GroupNonUniformShuffle);
		auto value = typed(0);
		auto identity = arithmetic == "sum" ? builder.declareNullValue(operationType)
			: (isFloat ? floatConstantOfType(builder, operationType, 1) : integerConstantOfType(builder, operationType, 1));
		auto accumulated = identity;
		auto active = quadBits(builder.declareConstantScalar<bool>(true));
		auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
		auto position = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, u32(3));
		auto base = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, u32(~3u));
		auto combine = arithmetic == "sum" ? (isFloat ? Opcode::FAdd : Opcode::IAdd)
			: (isFloat ? Opcode::FMul : Opcode::IMul);
		for (uint32_t i = 0; i < 4; ++i) {
			auto source = builder.encodeArithBinop(Opcode::IAdd, u32Type, base, u32(i));
			auto shuffled = builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, value, source });
			auto bit = builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, active, u32(1u << i));
			auto participating = builder.encodeOp(Opcode::INotEqual, boolType, { bit, u32(0) });
			auto ordered = builder.encodeOp(groupOperation == 1 ? Opcode::ULessThanEqual : Opcode::ULessThan,
				boolType, { u32(i), position });
			auto take = builder.encodeOp(Opcode::LogicalAnd, boolType, { participating, ordered });
			accumulated = builder.encodeArithBinop(combine, operationType, accumulated,
				builder.encodeOp(Opcode::Select, operationType, { take, shuffled, identity }));
		}
		resID = untyped(accumulated);
		return true;
	}
	if (quad && isFloat && !narrow && stage == Iridium::FunctionType::Fragment && entryBlock
		&& groupOperation == 0 && (arithmetic == "sum" || arithmetic == "product")) {
		// The initial fragment quad includes rasterization helpers. A clustered operation may omit them.
		builder.requireCapability(Capability::GroupNonUniformQuad);
		auto value = typed(0);
		auto broadcast = [&](uint32_t lane) {
			return builder.encodeOp(Opcode::GroupNonUniformQuadBroadcast, resultType, { scopeID, value, u32(lane) });
		};
		auto combine = arithmetic == "sum" ? Opcode::FAdd : Opcode::FMul;
		auto first = builder.encodeArithBinop(combine, resultType, broadcast(0), broadcast(1));
		auto second = builder.encodeArithBinop(combine, resultType, broadcast(2), broadcast(3));
		resID = builder.encodeArithBinop(combine, resultType, first, second);
		return true;
	}
	if (known && (groupOperation == 0 || arithmetic == "sum" || arithmetic == "product")) {
		builder.requireCapability(Capability::GroupNonUniformArithmetic);
		if (quad) {
			builder.requireCapability(Capability::GroupNonUniformClustered);
			groupOperation = 3;
		}
		auto arithmeticType = resultType;
		auto value = typed(0);
		bool unsignedMinMax = opcode == Opcode::GroupNonUniformUMin || opcode == Opcode::GroupNonUniformUMax;
		if (narrow && !isFloat) {
			// Widen the operands for comparisons and keep only the original low bits after arithmetic.
			bool signedMinMax = opcode == Opcode::GroupNonUniformSMin || opcode == Opcode::GroupNonUniformSMax;
			arithmeticType = signedMinMax ? integerTypeWithSign(builder, shaped(u32Type), true) : shaped(u32Type);
			value = builder.encodeOp(signedMinMax ? Opcode::SConvert : Opcode::UConvert, arithmeticType, { value });
		} else if (unsignedMinMax) {
			arithmeticType = integerTypeWithSign(builder, resultType, false);
			value = builder.encodeBitcast(arithmeticType, value);
		}
		auto operands = std::vector<ResultID> { scopeID, groupOperation, value };
		if (quad) {
			operands.push_back(u32(4));
		}
		resID = builder.encodeOp(opcode, arithmeticType, operands);
		if (narrow && !isFloat) {
			resID = builder.encodeUConvert(resultType, resID);
		} else if (unsignedMinMax) {
			resID = builder.encodeBitcast(resultType, resID);
		}
		return true;
	}

	// broadcasts and shuffles of the first operand
	if (operation == "broadcast_first") {
		if (quad) {
			builder.requireCapability(Capability::GroupNonUniformShuffle);
			auto active = quadBits(builder.declareConstantScalar<bool>(true));
			auto first = builder.encodeGLSLOp(GLSLOpcode::FindILsb, u32Type, { active });
			auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
			auto source = builder.encodeArithBinop(Opcode::BitwiseOr, u32Type,
				builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, u32(~3u)), first);
			resID = untyped(builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType,
				{ scopeID, typed(0), source }));
		} else {
			builder.requireCapability(Capability::GroupNonUniformBallot);
			resID = untyped(builder.encodeOp(Opcode::GroupNonUniformBroadcastFirst, operationType, { scopeID, typed(0) }));
		}
		return true;
	}
	if (operation == "broadcast") {
		auto value = typed(0);
		if (quad) {
			builder.requireCapability(Capability::GroupNonUniformShuffle);
			auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
			auto source = builder.encodeArithBinop(Opcode::BitwiseOr, u32Type,
				builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, self, u32(~3u)),
				builder.encodeArithBinop(Opcode::BitwiseAnd, u32Type, lane(1), u32(3)));
			resID = untyped(builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, value, source }));
			return true;
		}
		auto laneValue = DynamicLLVM::LLVMGetOperand(inst, 1);
		if (arguments > 1 && DynamicLLVM::LLVMIsAConstantInt(laneValue)) {
			builder.requireCapability(Capability::GroupNonUniformBallot);
			resID = builder.encodeOp(Opcode::GroupNonUniformBroadcast, operationType, { scopeID, value, builder.declareConstantScalar<uint32_t>(static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(laneValue))) });
		} else {
			builder.requireCapability(Capability::GroupNonUniformShuffle);
			resID = builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, value, lane(1) });
		}
		resID = untyped(resID);
		return true;
	}
	bool shuffle = operation == "shuffle";
	bool xorShuffle = operation == "shuffle_xor";
	bool down = operation == "shuffle_down";
	bool up = operation == "shuffle_up";
	if (shuffle || xorShuffle || down || up) {
		builder.requireCapability(down || up ? Capability::GroupNonUniformShuffleRelative : Capability::GroupNonUniformShuffle);
		auto opcodeForShuffle = shuffle ? Opcode::GroupNonUniformShuffle : (xorShuffle ? Opcode::GroupNonUniformShuffleXor : (down ? Opcode::GroupNonUniformShuffleDown : Opcode::GroupNonUniformShuffleUp));
		auto value = typed(0);
		auto delta = lane(1);
		resID = builder.encodeOp(opcodeForShuffle, operationType, { scopeID, value, delta });
		if (down || up) {
			// the lanes with no lane delta lanes down (or up) in the subgroup keep their value, where SPIR-V leaves the
			// result undefined
			auto self = subgroupInput(BuiltinID::SubgroupLocalInvocationId);
			auto inside = down
				? builder.encodeOp(Opcode::ULessThan, boolType, { builder.encodeArithBinop(Opcode::IAdd, u32Type, self, delta), subgroupInput(BuiltinID::SubgroupSize) })
				: builder.encodeOp(Opcode::UGreaterThanEqual, boolType, { self, delta });
			resID = builder.encodeOp(Opcode::Select, operationType, { inside, resID, value });
		}
		resID = untyped(resID);
		return true;
	}
	bool fillDown = operation == "shuffle_and_fill_down";
	bool fillUp = operation == "shuffle_and_fill_up";
	if (fillDown || fillUp) {
		// (data, filling, delta, modulo): the subgroup (or quad-group) is split into vectors of modulo lanes, a power of
		// two. Each lane reads data from the lane delta lanes down (or up) in its vector, and the lanes past the end of
		// the vector read filling from the lane that many lanes past its other end instead.
		builder.requireCapability(Capability::GroupNonUniformShuffle);
		auto data = typed(0);
		auto filling = typed(1);
		auto delta = lane(2);
		auto [source, inside] = withinGroup(lane(3), delta, fillDown);
		resID = untyped(builder.encodeOp(Opcode::Select, operationType, {
			inside,
			builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, data, source }),
			builder.encodeOp(Opcode::GroupNonUniformShuffle, operationType, { scopeID, filling, source }),
		}));
		return true;
	}

	throw ImpossibleResultID("unsupported simdgroup function " + std::string(name));
}

// The same integer type, scalar or vector, with the given signedness. LLVM integers have no sign, while
// some SPIR-V instructions require their operands or result to be unsigned.
static Iridium::SPIRV::ResultID integerTypeWithSign(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, bool isSigned) {
	using namespace Iridium::SPIRV;
	auto type = *builder.reverseLookupType(typeID);
	if (type.backingType == Type::BackingType::Vector) {
		return builder.declareType(Type(Type::VectorTag {}, type.entryCount, integerTypeWithSign(builder, type.targetType, isSigned)));
	}
	if (type.backingType != Type::BackingType::Integer) {
		throw ImpossibleResultID("expected an integer type");
	}
	return builder.declareType(Type(Type::IntegerTag {}, type.scalarWidth, isSigned));
}

// An integer constant of the given scalar or vector integer type (every lane holds `value`).
static Iridium::SPIRV::ResultID integerConstantOfType(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, int64_t value) {
	using namespace Iridium::SPIRV;
	auto type = *builder.reverseLookupType(typeID);
	if (type.backingType == Type::BackingType::Vector) {
		std::vector<ResultID> lanes(type.entryCount, integerConstantOfType(builder, type.targetType, value));
		return builder.declareConstantComposite(typeID, lanes);
	}
	// the constant has the signedness of the type: an OpSelect or OpPhi needs operands of its result type
	bool isSigned = type.integerIsSigned;
	switch (type.scalarWidth) {
		case 8: return isSigned ? builder.declareConstantScalar<int8_t>(value) : builder.declareConstantScalar<uint8_t>(value);
		case 16: return isSigned ? builder.declareConstantScalar<int16_t>(value) : builder.declareConstantScalar<uint16_t>(value);
		case 32: return isSigned ? builder.declareConstantScalar<int32_t>(value) : builder.declareConstantScalar<uint32_t>(value);
		case 64: return isSigned ? builder.declareConstantScalar<int64_t>(value) : builder.declareConstantScalar<uint64_t>(value);
		default: throw ImpossibleResultID("unsupported integer width " + std::to_string(type.scalarWidth));
	}
}

// A floating-point constant of the given scalar or vector float type.
static Iridium::SPIRV::ResultID floatConstantOfType(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID typeID, double value) {
	using namespace Iridium::SPIRV;
	auto type = *builder.reverseLookupType(typeID);
	if (type.backingType == Type::BackingType::Vector) {
		std::vector<ResultID> lanes(type.entryCount, floatConstantOfType(builder, type.targetType, value));
		return builder.declareConstantComposite(typeID, lanes);
	}
	switch (type.scalarWidth) {
		case 16: {
			Iridium::Float16 half = value;
			return builder.declareConstantScalar<const Iridium::Float16*>(&half);
		}
		case 32: return builder.declareConstantScalar<float>(value);
		case 64: return builder.declareConstantScalar<double>(value);
		default: throw ImpossibleResultID("unsupported float width " + std::to_string(type.scalarWidth));
	}
}

// Whether an LLVM type is i1 or a vector of i1, which translate to SPIR-V booleans.
static bool isLLVMBoolean(LLVMTypeRef type) {
	if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind) {
		type = DynamicLLVM::LLVMGetElementType(type);
	}
	return DynamicLLVM::LLVMGetTypeKind(type) == LLVMIntegerTypeKind && DynamicLLVM::LLVMGetIntTypeWidth(type) == 1;
}

// Emits `opcode` with an unsigned result type, as SPIR-V requires for UConvert, UDiv, UMod and
// ConvertFToU, and reinterprets the result as `typeID`.
static Iridium::SPIRV::ResultID encodeUnsignedResultOp(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::Opcode opcode, Iridium::SPIRV::ResultID typeID, const std::vector<uint32_t>& operands) {
	auto unsignedType = integerTypeWithSign(builder, typeID, false);
	auto result = builder.encodeOp(opcode, unsignedType, operands);
	return unsignedType == typeID ? result : builder.encodeBitcast(typeID, result);
}

// Whether `value` is a bitcast to a vector of more than four components, which Vulkan has no type for. Such a
// vector, like the `<12 x i8>` view of a `<3 x i32>`, is typically only there to have its elements extracted, so the
// bitcast is not translated and each extractelement takes its bits from the bitcast's operand (see
// encodeWideVectorElement).
static bool isWideVectorBitcast(LLVMValueRef value) {
	if (DynamicLLVM::LLVMGetValueKind(value) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(value) != LLVMBitCast) {
		return false;
	}
	auto type = DynamicLLVM::LLVMTypeOf(value);
	return DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind && DynamicLLVM::LLVMGetVectorSize(type) > 4;
}

// Element `index` of the wide vector that the bitcast `bitcast` produces (see isWideVectorBitcast), of type `type`,
// taken from the bits of the bitcast's operand: a scalar or vector whose elements are a whole multiple of the
// result's elements wide. Elements are little-endian, so element i of a <12 x i8> view of a <3 x i32> is byte
// i % 4 of element i / 4.
static Iridium::SPIRV::ResultID encodeWideVectorElement(Iridium::SPIRV::Builder& builder, LLVMValueRef bitcast, LLVMValueRef index, Iridium::SPIRV::ResultID type) {
	using namespace Iridium::SPIRV;

	auto source = DynamicLLVM::LLVMGetOperand(bitcast, 0);
	auto sourceLLVMType = DynamicLLVM::LLVMTypeOf(source);
	bool sourceIsVector = DynamicLLVM::LLVMGetTypeKind(sourceLLVMType) == LLVMVectorTypeKind;
	auto sourceElementType = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, sourceIsVector ? DynamicLLVM::LLVMGetElementType(sourceLLVMType) : sourceLLVMType));
	auto elementType = *builder.reverseLookupType(type);
	auto sourceWidth = sourceElementType.scalarWidth;
	auto width = elementType.scalarWidth;
	bool scalars = (sourceElementType.backingType == Type::BackingType::Integer || sourceElementType.backingType == Type::BackingType::FloatingPoint)
		&& (elementType.backingType == Type::BackingType::Integer || elementType.backingType == Type::BackingType::FloatingPoint);
	if (!scalars || width == 0 || sourceWidth % width != 0) {
		throw ImpossibleResultID("bitcast to a vector of more than 4 components from elements that are not a multiple of its elements");
	}
	auto ratio = sourceWidth / width;
	auto sourceID = llvmValueToResultID(builder, source);
	auto sourceElementTypeID = builder.declareType(sourceElementType);
	auto unsignedSourceType = builder.declareType(Type(Type::IntegerTag {}, sourceWidth, false));
	auto unsignedType = builder.declareType(Type(Type::IntegerTag {}, width, false));

	// the source element and the bit offset of the result in it
	ResultID element;
	ResultID shift;
	if (DynamicLLVM::LLVMIsAConstantInt(index)) {
		auto position = DynamicLLVM::LLVMConstIntGetZExtValue(index);
		if (position >= DynamicLLVM::LLVMGetVectorSize(DynamicLLVM::LLVMTypeOf(bitcast))) {
			// an index past the end gives poison
			return builder.declareUndefinedValue(type);
		}
		element = sourceIsVector ? builder.encodeCompositeExtract(sourceElementTypeID, sourceID, { static_cast<uint32_t>(position / ratio) }) : sourceID;
		shift = builder.declareConstantScalar<uint32_t>(static_cast<uint32_t>((position % ratio) * width));
	} else {
		auto indexID = llvmValueToResultID(builder, index);
		ResultID indexType;
		if (DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(index)) == 1) {
			// an i1 index is a SPIR-V boolean
			indexType = builder.declareType(Type(Type::IntegerTag {}, 32, false));
			indexID = builder.encodeOp(Opcode::Select, indexType, { indexID, integerConstantOfType(builder, indexType, 1), integerConstantOfType(builder, indexType, 0) });
		} else {
			indexType = integerTypeWithSign(builder, llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(index)), false);
			indexID = builder.encodeBitcast(indexType, indexID);
		}
		auto ratioID = integerConstantOfType(builder, indexType, ratio);
		element = sourceIsVector ? builder.encodeVectorExtractDynamic(sourceElementTypeID, sourceID, builder.encodeArithBinop(Opcode::UDiv, indexType, indexID, ratioID)) : sourceID;
		shift = builder.encodeArithBinop(Opcode::IMul, indexType, builder.encodeArithBinop(Opcode::UMod, indexType, indexID, ratioID), integerConstantOfType(builder, indexType, width));
	}

	auto bits = builder.encodeBitcast(unsignedSourceType, element);
	bits = builder.encodeArithBinop(Opcode::ShiftRightLogical, unsignedSourceType, bits, shift);
	auto result = builder.encodeUConvert(unsignedType, bits);
	return unsignedType == type ? result : builder.encodeBitcast(type, result);
}

static std::vector<std::string_view> splitAirName(std::string_view name) {
	std::vector<std::string_view> parts;
	while (true) {
		auto dot = name.find('.');
		parts.push_back(name.substr(0, dot));
		if (dot == std::string_view::npos) {
			break;
		}
		name.remove_prefix(dot + 1);
	}
	return parts;
}

// llvm.copysign.<type>: the first operand with the sign bit of the second, both taken as bits, so that NaNs and
// zeros keep or take their signs too
static bool translateCopysign(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	if (name.substr(0, 14) != "llvm.copysign.") {
		return false;
	}
	auto info = *builder.reverseLookupType(type);
	bool vector = info.backingType == Type::BackingType::Vector;
	auto width = (vector ? *builder.reverseLookupType(info.targetType) : info).scalarWidth;
	auto bitsScalar = builder.declareType(Type(Type::IntegerTag {}, width, false));
	auto bitsType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, bitsScalar)) : bitsScalar;
	uint64_t signBit = uint64_t(1) << (width - 1);
	auto bits = [&](unsigned index) {
		return builder.encodeBitcast(bitsType, llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, index)));
	};
	auto magnitude = builder.encodeArithBinop(Opcode::BitwiseAnd, bitsType, bits(0), integerConstantOfType(builder, bitsType, static_cast<int64_t>(signBit - 1)));
	auto sign = builder.encodeArithBinop(Opcode::BitwiseAnd, bitsType, bits(1), integerConstantOfType(builder, bitsType, static_cast<int64_t>(signBit)));
	resID = builder.encodeBitcast(type, builder.encodeArithBinop(Opcode::BitwiseOr, bitsType, magnitude, sign));
	return true;
}

// llvm.fma.<type> and llvm.fmuladd.<type>: a * b + c. fma must round once; fmuladd may round once or twice, so
// GLSL.std.450 Fma, which rounds once where the device can, serves both
static bool translateFusedMultiplyAdd(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	if (name.substr(0, 9) != "llvm.fma." && name.substr(0, 13) != "llvm.fmuladd.") {
		return false;
	}
	std::vector<ResultID> arguments;
	for (unsigned i = 0; i < 3; ++i) {
		arguments.push_back(llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, i)));
	}
	resID = builder.encodeGLSLOp(GLSLOpcode::Fma, type, arguments);
	return true;
}

// The LLVM minimum, maximum and absolute value intrinsics, on scalars or vectors of any width:
//   llvm.minnum, llvm.maxnum: IEEE minNum and maxNum (a NaN operand gives the other operand; either zero of two
//     zeros), which GLSL.std.450 NMin and NMax are
//   llvm.minimumnum, llvm.maximumnum: the same, with -0 below +0
//   llvm.minimum, llvm.maximum: a NaN operand gives NaN, and -0 is below +0
//   llvm.smin, llvm.smax, llvm.umin, llvm.umax, llvm.abs: signed and unsigned integer minimum and maximum, and the
//     absolute value (whose second operand only says whether the minimum value gives poison)
static bool translateMinMaxIntrinsic(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	if (name.substr(0, 5) != "llvm.") {
		return false;
	}
	auto parts = splitAirName(name);
	if (parts.size() < 3) {
		return false;
	}
	auto fn = parts[1];
	auto operand = [&](unsigned index) {
		return llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, index));
	};

	static const std::pair<std::string_view, GLSLOpcode> integerOps[] = {
		{ "smin", GLSLOpcode::SMin }, { "smax", GLSLOpcode::SMax }, { "umin", GLSLOpcode::UMin }, { "umax", GLSLOpcode::UMax },
	};
	for (auto& [opName, opcode]: integerOps) {
		if (fn == opName) {
			resID = builder.encodeGLSLOp(opcode, type, { operand(0), operand(1) });
			return true;
		}
	}
	if (fn == "abs") {
		resID = builder.encodeGLSLOp(GLSLOpcode::SAbs, type, { operand(0) });
		return true;
	}
	if (fn == "minnum" || fn == "maxnum") {
		resID = builder.encodeGLSLOp(fn == "minnum" ? GLSLOpcode::NMin : GLSLOpcode::NMax, type, { operand(0), operand(1) });
		return true;
	}

	bool minimum = fn == "minimum" || fn == "minimumnum";
	bool propagateNaN = fn == "minimum" || fn == "maximum";
	if (!minimum && fn != "maximum" && fn != "maximumnum") {
		return false;
	}
	auto info = *builder.reverseLookupType(type);
	bool vector = info.backingType == Type::BackingType::Vector;
	auto width = (vector ? *builder.reverseLookupType(info.targetType) : info).scalarWidth;
	auto bitsScalar = builder.declareType(Type(Type::IntegerTag {}, width, false));
	auto bitsType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, bitsScalar)) : bitsScalar;
	auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
	auto boolType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
	auto a = operand(0);
	auto b = operand(1);
	auto result = builder.encodeGLSLOp(minimum ? GLSLOpcode::FMin : GLSLOpcode::FMax, type, { a, b });
	// equal operands differ at most in the sign of a zero: the minimum has the sign bit of either, the maximum
	// that of both
	auto bitsA = builder.encodeBitcast(bitsType, a);
	auto bitsB = builder.encodeBitcast(bitsType, b);
	auto sameValue = builder.encodeBitcast(type, builder.encodeArithBinop(minimum ? Opcode::BitwiseOr : Opcode::BitwiseAnd, bitsType, bitsA, bitsB));
	result = builder.encodeOp(Opcode::Select, type, { builder.encodeOp(Opcode::FOrdEqual, boolType, { a, b }), sameValue, result });
	// FMin and FMax leave the result of a NaN operand undefined
	auto aIsNaN = builder.encodeOp(Opcode::IsNan, boolType, { a });
	auto bIsNaN = builder.encodeOp(Opcode::IsNan, boolType, { b });
	result = builder.encodeOp(Opcode::Select, type, { bIsNaN, propagateNaN ? b : a, result });
	resID = builder.encodeOp(Opcode::Select, type, { aIsNaN, propagateNaN ? a : b, result });
	return true;
}

// "f32", "f16", "v3f32", ...
static bool airTypeTokenIsFloat(std::string_view token) {
	if (!token.empty() && token[0] == 'v') {
		token.remove_prefix(1);
		while (!token.empty() && token[0] >= '0' && token[0] <= '9') {
			token.remove_prefix(1);
		}
	}
	return !token.empty() && token[0] == 'f';
}

// popcount, clz, ctz or reverse_bits of `value`, whose type is the unsigned integer scalar or vector type
// `type`. Vulkan allows OpBitCount and OpBitReverse, and GLSL.std.450 allows FindUMsb and FindILsb, only on
// 32-bit integers, so a narrower integer is zero-extended to 32 bits and a 64-bit one split into two halves.
static Iridium::SPIRV::ResultID encodeBitCount(Iridium::SPIRV::Builder& builder, std::string_view fn, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID value) {
	using namespace Iridium::SPIRV;

	auto info = *builder.reverseLookupType(type);
	bool vector = info.backingType == Type::BackingType::Vector;
	unsigned width = (vector ? *builder.reverseLookupType(info.targetType) : info).scalarWidth;
	auto u32Type = builder.declareType(Type(Type::IntegerTag {}, 32, false));
	auto wordType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, u32Type)) : u32Type;
	auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
	auto boolType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
	auto word = [&](int64_t constant) {
		return integerConstantOfType(builder, wordType, constant);
	};
	auto isZero = [&](ResultID w) {
		return builder.encodeOp(Opcode::IEqual, boolType, { w, word(0) });
	};

	// the count for the low `bits` bits of a word, whose other bits are zero
	auto count = [&](ResultID w, unsigned bits) {
		if (fn == "popcount") {
			return builder.encodeOp(Opcode::BitCount, wordType, { w });
		}
		if (fn == "reverse_bits") {
			auto reversed = builder.encodeOp(Opcode::BitReverse, wordType, { w });
			return bits == 32 ? reversed : builder.encodeArithBinop(Opcode::ShiftRightLogical, wordType, reversed, word(32 - bits));
		}
		if (fn == "clz") {
			// FindUMsb is the index of the highest set bit, -1 for zero: bits - 1 minus that is the number of
			// leading zeros, and `bits` for zero
			return builder.encodeArithBinop(Opcode::ISub, wordType, word(bits - 1), builder.encodeGLSLOp(GLSLOpcode::FindUMsb, wordType, { w }));
		}
		// FindILsb is the index of the lowest set bit, -1 for zero, where the number of trailing zeros is `bits`
		return builder.encodeOp(Opcode::Select, wordType, { isZero(w), word(bits), builder.encodeGLSLOp(GLSLOpcode::FindILsb, wordType, { w }) });
	};

	if (width == 32) {
		return count(value, 32);
	}
	if (width < 32) {
		return builder.encodeUConvert(type, count(builder.encodeUConvert(wordType, value), width));
	}

	auto low = builder.encodeUConvert(wordType, value);
	auto high = builder.encodeUConvert(wordType, builder.encodeArithBinop(Opcode::ShiftRightLogical, type, value, integerConstantOfType(builder, type, 32)));
	if (fn == "reverse_bits") {
		// the reversed low half is the high half of the result
		auto top = builder.encodeArithBinop(Opcode::ShiftLeftLogical, type, builder.encodeUConvert(type, count(low, 32)), integerConstantOfType(builder, type, 32));
		return builder.encodeArithBinop(Opcode::BitwiseOr, type, top, builder.encodeUConvert(type, count(high, 32)));
	}
	ResultID result;
	if (fn == "popcount") {
		result = builder.encodeArithBinop(Opcode::IAdd, wordType, count(low, 32), count(high, 32));
	} else if (fn == "clz") {
		// the leading zeros of the high half, and all of them and those of the low half when it is zero
		result = builder.encodeOp(Opcode::Select, wordType, { isZero(high), builder.encodeArithBinop(Opcode::IAdd, wordType, word(32), count(low, 32)), count(high, 32) });
	} else {
		result = builder.encodeOp(Opcode::Select, wordType, { isZero(low), builder.encodeArithBinop(Opcode::IAdd, wordType, word(32), count(high, 32)), count(low, 32) });
	}
	return builder.encodeUConvert(type, result);
}

// Translates the AIR math, relational, conversion and derivative intrinsics that map directly onto a
// SPIR-V or GLSL.std.450 instruction. Returns false when `name` is not one of them.
// Saturating integer addition and subtraction (MSL's addsat and subsat, LLVM's llvm.[us](add|sub).sat): the
// wrapped result, or the type's limit in the direction the exact result left the range. `type` is a scalar or
// vector integer type; the operands have it.
static Iridium::SPIRV::ResultID encodeSaturatingAddSub(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID type, bool isSigned, bool subtract, Iridium::SPIRV::ResultID lhs, Iridium::SPIRV::ResultID rhs) {
	using namespace Iridium::SPIRV;
	auto info = *builder.reverseLookupType(type);
	bool vector = info.backingType == Type::BackingType::Vector;
	auto scalarInfo = vector ? *builder.reverseLookupType(info.targetType) : info;
	auto width = scalarInfo.scalarWidth;
	auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
	auto boolType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
	auto zero = integerConstantOfType(builder, type, 0);
	auto value = builder.encodeArithBinop(subtract ? Opcode::ISub : Opcode::IAdd, type, lhs, rhs);
	if (!isSigned && width == 64) {
		// NVIDIA's driver (seen with 620.73) recognizes "compare, then select the limit" on 64-bit operands as its
		// saturating instruction and then drops the high half of a result that needs no saturation. The carry or
		// borrow out of the top bit is therefore computed with bit operations.
		auto all = integerConstantOfType(builder, type, -1);
		auto binary = [&](Opcode opcode, ResultID a, ResultID b) { return builder.encodeArithBinop(opcode, type, a, b); };
		auto first = subtract ? binary(Opcode::BitwiseXor, lhs, all) : lhs;
		auto second = subtract ? value : binary(Opcode::BitwiseXor, value, all);
		auto carry = binary(Opcode::BitwiseOr, binary(Opcode::BitwiseAnd, first, rhs),
			binary(Opcode::BitwiseAnd, binary(Opcode::BitwiseOr, first, rhs), second));
		auto mask = binary(Opcode::ISub, zero, binary(Opcode::ShiftRightLogical, carry, integerConstantOfType(builder, type, 63)));
		return subtract ? binary(Opcode::BitwiseAnd, value, binary(Opcode::BitwiseXor, mask, all)) : binary(Opcode::BitwiseOr, value, mask);
	}
	if (!isSigned) {
		// the subtrahend is the larger, or the sum wrapped around (it is less than an operand)
		if (subtract) {
			auto under = builder.encodeOp(Opcode::ULessThan, boolType, { lhs, rhs });
			return builder.encodeOp(Opcode::Select, type, { under, zero, value });
		}
		auto over = builder.encodeOp(Opcode::ULessThan, boolType, { value, lhs });
		return builder.encodeOp(Opcode::Select, type, { over, integerConstantOfType(builder, type, -1), value });
	}
	// signed: a sum of operands of one sign, or a difference of operands of different signs, whose result has the
	// other sign has overflowed, towards the sign of the left operand
	auto signs = subtract
		? builder.encodeArithBinop(Opcode::BitwiseAnd, type, builder.encodeArithBinop(Opcode::BitwiseXor, type, lhs, rhs), builder.encodeArithBinop(Opcode::BitwiseXor, type, lhs, value))
		: builder.encodeArithBinop(Opcode::BitwiseAnd, type, builder.encodeArithBinop(Opcode::BitwiseXor, type, lhs, value), builder.encodeArithBinop(Opcode::BitwiseXor, type, rhs, value));
	auto overflow = builder.encodeOp(Opcode::SLessThan, boolType, { signs, zero });
	auto negative = builder.encodeOp(Opcode::SLessThan, boolType, { lhs, zero });
	auto maximum = static_cast<int64_t>((uint64_t(1) << (width - 1)) - 1);
	auto limit = builder.encodeOp(Opcode::Select, type, { negative, integerConstantOfType(builder, type, -maximum - 1), integerConstantOfType(builder, type, maximum) });
	return builder.encodeOp(Opcode::Select, type, { overflow, limit, value });
}

// The magnitude of the difference of two integers (MSL's absdiff), which always fits the unsigned type of their
// width: the larger minus the smaller, with wrapping.
static Iridium::SPIRV::ResultID encodeAbsoluteDifference(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID type, bool isSigned, Iridium::SPIRV::ResultID lhs, Iridium::SPIRV::ResultID rhs) {
	using namespace Iridium::SPIRV;
	auto info = *builder.reverseLookupType(type);
	bool vector = info.backingType == Type::BackingType::Vector;
	auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
	auto boolType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
	auto greater = builder.encodeOp(isSigned ? Opcode::SGreaterThan : Opcode::UGreaterThan, boolType, { lhs, rhs });
	auto forward = builder.encodeArithBinop(Opcode::ISub, type, lhs, rhs);
	auto backward = builder.encodeArithBinop(Opcode::ISub, type, rhs, lhs);
	return builder.encodeOp(Opcode::Select, type, { greater, forward, backward });
}

// The first three channels of a four-component float vector encoded from linear to sRGB, clamped to 0 to 1; the alpha
// is left alone.
static Iridium::SPIRV::ResultID encodeSrgb(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID value) {
	using namespace Iridium::SPIRV;

	auto f32 = builder.declareType(Type(Type::FloatTag {}, 32));
	auto vectorType = builder.declareType(Type(Type::VectorTag {}, 4, f32));
	auto boolean = builder.declareType(Type(Type::BooleanTag {}));
	auto zero = builder.declareConstantScalar<float>(0.0f);
	auto one = builder.declareConstantScalar<float>(1.0f);
	auto threshold = builder.declareConstantScalar<float>(0.0031308f);
	auto linearScale = builder.declareConstantScalar<float>(12.92f);
	auto offset = builder.declareConstantScalar<float>(0.055f);
	auto scale = builder.declareConstantScalar<float>(1.055f);
	auto exponent = builder.declareConstantScalar<float>(1.0f / 2.4f);
	std::vector<uint32_t> channels;
	for (uint32_t channel = 0; channel < 4; ++channel) {
		auto channelValue = builder.encodeCompositeExtract(f32, value, { channel });
		if (channel < 3) {
			// NClamp maps NaN to 0 and clamps to [0, 1]; NMax keeps the Pow base strictly positive
			auto clamped = builder.encodeGLSLOp(GLSLOpcode::NClamp, f32, { channelValue, zero, one });
			auto isLinearSegment = builder.encodeOp(Opcode::FOrdLessThanEqual, boolean, { clamped, threshold });
			auto linear = builder.encodeArithBinop(Opcode::FMul, f32, clamped, linearScale);
			auto safeBase = builder.encodeGLSLOp(GLSLOpcode::NMax, f32, { clamped, threshold });
			auto curved = builder.encodeArithBinop(Opcode::FSub, f32, builder.encodeArithBinop(Opcode::FMul, f32, builder.encodePow(f32, safeBase, exponent), scale), offset);
			channelValue = builder.encodeOp(Opcode::Select, f32, { isLinearSegment, linear, curved });
		}
		channels.push_back(channelValue);
	}
	return builder.encodeOp(Opcode::CompositeConstruct, vectorType, channels);
}

// The first three channels of an sRGB storage texel decoded to linear; alpha is left alone.
static Iridium::SPIRV::ResultID decodeSrgb(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID value) {
	using namespace Iridium::SPIRV;
	auto f32 = builder.declareType(Type(Type::FloatTag {}, 32));
	auto vectorType = builder.declareType(Type(Type::VectorTag {}, 4, f32));
	auto boolean = builder.declareType(Type(Type::BooleanTag {}));
	auto threshold = builder.declareConstantScalar<float>(0.04045f);
	auto linearScale = builder.declareConstantScalar<float>(12.92f);
	auto offset = builder.declareConstantScalar<float>(0.055f);
	auto scale = builder.declareConstantScalar<float>(1.055f);
	auto exponent = builder.declareConstantScalar<float>(2.4f);
	std::vector<uint32_t> channels;
	for (uint32_t channel = 0; channel < 4; ++channel) {
		auto channelValue = builder.encodeCompositeExtract(f32, value, { channel });
		if (channel < 3) {
			auto isLinear = builder.encodeOp(Opcode::FOrdLessThanEqual, boolean, { channelValue, threshold });
			auto linear = builder.encodeArithBinop(Opcode::FDiv, f32, channelValue, linearScale);
			auto base = builder.encodeArithBinop(Opcode::FDiv, f32,
				builder.encodeArithBinop(Opcode::FAdd, f32, channelValue, offset), scale);
			auto curved = builder.encodePow(f32, base, exponent);
			channelValue = builder.encodeOp(Opcode::Select, f32, { isLinear, linear, curved });
		}
		channels.push_back(channelValue);
	}
	return builder.encodeOp(Opcode::CompositeConstruct, vectorType, channels);
}

// Lavapipe can miscompile a constant negative PackSnorm4x8 whose bytes are
// stored separately. Fold literal SNORM vectors before the driver sees them.
// Evidence and test: the signed pixel in explicit-imageblock-ibtypes.
static std::optional<uint32_t> foldSnormPack(const Iridium::PixelFormat& format, LLVMValueRef value) {
	if (format.encoding != Iridium::PixelEncoding::Snorm || format.wordBits != 32
		|| !DynamicLLVM::LLVMIsConstant(value)) {
		return std::nullopt;
	}

	const unsigned bits = format.bits[0];
	const unsigned mask = (1u << bits) - 1;
	uint32_t word = 0;
	for (unsigned i = 0; i < format.channels; ++i) {
		auto lane = DynamicLLVM::LLVMGetAggregateElement(value, i);
		if (!lane || DynamicLLVM::LLVMGetValueKind(lane) != LLVMConstantFPValueKind) {
			return std::nullopt;
		}
		LLVMBool losesInfo = false;
		const double sample = DynamicLLVM::LLVMConstRealGetDouble(lane, &losesInfo);
		if (std::isnan(sample)) return std::nullopt;
		const double scaled = std::clamp(sample, -1.0, 1.0) * (mask >> 1);
		const auto lower = static_cast<int32_t>(std::floor(scaled));
		const double fraction = scaled - lower;
		const auto rounded = lower + (fraction > 0.5 || (fraction == 0.5 && lower % 2 != 0));
		word |= (static_cast<uint32_t>(rounded) & mask) << (i * bits);
	}
	return word;
}

static bool translateAirIntrinsic(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;

	auto operand = [&](unsigned index) {
		return llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, index));
	};

	auto parts = splitAirName(name);
	if (parts.size() < 3 || parts[0] != "air") {
		return false;
	}

	std::string_view fn = parts[1];
	if (fn.substr(0, 5) == "fast_") {
		fn.remove_prefix(5);
	} else if (fn.substr(0, 8) == "precise_") {
		fn.remove_prefix(8);
	}

	// floating-point functions: air.<fn>.<type>
	if (parts.size() == 3 && airTypeTokenIsFloat(parts[2])) {
		struct MathOp {
			std::string_view name;
			GLSLOpcode opcode;
			unsigned arity;
		};
		static const MathOp mathOps[] = {
			{ "sqrt", GLSLOpcode::Sqrt, 1 }, { "rsqrt", GLSLOpcode::InverseSqrt, 1 }, { "pow", GLSLOpcode::Pow, 2 },
			{ "powr", GLSLOpcode::Pow, 2 }, { "exp", GLSLOpcode::Exp, 1 }, { "exp2", GLSLOpcode::Exp2, 1 },
			{ "log", GLSLOpcode::Log, 1 }, { "log2", GLSLOpcode::Log2, 1 }, { "sin", GLSLOpcode::Sin, 1 },
			{ "cos", GLSLOpcode::Cos, 1 }, { "tan", GLSLOpcode::Tan, 1 }, { "asin", GLSLOpcode::Asin, 1 },
			{ "acos", GLSLOpcode::Acos, 1 }, { "atan", GLSLOpcode::Atan, 1 }, { "atan2", GLSLOpcode::Atan2, 2 },
			{ "sinh", GLSLOpcode::Sinh, 1 }, { "cosh", GLSLOpcode::Cosh, 1 }, { "tanh", GLSLOpcode::Tanh, 1 },
			{ "asinh", GLSLOpcode::Asinh, 1 }, { "acosh", GLSLOpcode::Acosh, 1 },
			{ "fabs", GLSLOpcode::FAbs, 1 }, { "floor", GLSLOpcode::Floor, 1 }, { "ceil", GLSLOpcode::Ceil, 1 },
			{ "fract", GLSLOpcode::Fract, 1 }, { "rint", GLSLOpcode::RoundEven, 1 },
			{ "trunc", GLSLOpcode::Trunc, 1 }, { "sign", GLSLOpcode::FSign, 1 }, { "fmin", GLSLOpcode::FMin, 2 },
			{ "fmax", GLSLOpcode::FMax, 2 }, { "fma", GLSLOpcode::Fma, 3 }, { "mix", GLSLOpcode::FMix, 3 },
			{ "clamp", GLSLOpcode::FClamp, 3 }, { "step", GLSLOpcode::Step, 2 }, { "smoothstep", GLSLOpcode::SmoothStep, 3 },
			{ "normalize", GLSLOpcode::Normalize, 1 }, { "length", GLSLOpcode::Length, 1 }, { "distance", GLSLOpcode::Distance, 2 },
			{ "cross", GLSLOpcode::Cross, 2 }, { "reflect", GLSLOpcode::Reflect, 2 },
		};

		for (auto& op: mathOps) {
			if (op.name == fn) {
				std::vector<ResultID> arguments;
				for (unsigned i = 0; i < op.arity; ++i) {
					arguments.push_back(operand(i));
				}
				resID = builder.encodeGLSLOp(op.opcode, type, arguments);
				return true;
			}
		}

		if (fn == "round") {
			// MSL rounds halfway cases away from zero, which GLSL.std.450's Round leaves to the implementation: round
			// towards zero, and away from it if the part cut off, which is exact, is at least a half
			auto x = operand(0);
			auto info = *builder.reverseLookupType(type);
			auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
			auto boolType = info.backingType == Type::BackingType::Vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
			auto truncated = builder.encodeGLSLOp(GLSLOpcode::Trunc, type, { x });
			auto fraction = builder.encodeGLSLOp(GLSLOpcode::FAbs, type, { builder.encodeArithBinop(Opcode::FSub, type, x, truncated) });
			auto away = builder.encodeOp(Opcode::FOrdGreaterThanEqual, boolType, { fraction, floatConstantOfType(builder, type, 0.5) });
			auto rounded = builder.encodeArithBinop(Opcode::FAdd, type, truncated, builder.encodeGLSLOp(GLSLOpcode::FSign, type, { x }));
			resID = builder.encodeOp(Opcode::Select, type, { away, rounded, truncated });
			return true;
		}
		if (fn == "saturate") {
			resID = builder.encodeGLSLOp(GLSLOpcode::FClamp, type, { operand(0), floatConstantOfType(builder, type, 0), floatConstantOfType(builder, type, 1) });
			return true;
		}
		if (fn == "fmod") {
			// MSL's fmod is C's: the result has the sign of x, as OpFRem's does
			resID = builder.encodeOp(Opcode::FRem, type, { operand(0), operand(1) });
			return true;
		}
		if (fn == "fmin3" || fn == "fmax3" || fn == "fmedian3") {
			// the minimum, the maximum and the middle value of three floats, MSL's fmin3, fmax3 and fmedian3
			auto min = [&](ResultID a, ResultID b) { return builder.encodeGLSLOp(GLSLOpcode::FMin, type, { a, b }); };
			auto max = [&](ResultID a, ResultID b) { return builder.encodeGLSLOp(GLSLOpcode::FMax, type, { a, b }); };
			auto x = operand(0), y = operand(1), z = operand(2);
			if (fn == "fmin3") {
				resID = min(x, min(y, z));
			} else if (fn == "fmax3") {
				resID = max(x, max(y, z));
			} else {
				resID = max(min(x, y), min(max(x, y), z));
			}
			return true;
		}
		if (fn == "dot") {
			resID = builder.encodeArithBinop(Opcode::Dot, type, operand(0), operand(1));
			return true;
		}
		if (fn == "exp10") {
			// GLSL.std.450 has no base-10 functions; MSL defines its fast exp10 and log10 like this
			resID = builder.encodeGLSLOp(GLSLOpcode::Exp2, type, { builder.encodeArithBinop(Opcode::FMul, type, operand(0), floatConstantOfType(builder, type, 3.321928094887362)) });
			return true;
		}
		if (fn == "log10") {
			resID = builder.encodeArithBinop(Opcode::FMul, type, builder.encodeGLSLOp(GLSLOpcode::Log2, type, { operand(0) }), floatConstantOfType(builder, type, 0.30102999566398120));
			return true;
		}
		if (fn == "sincos") {
			// the sine is the result; the cosine is stored where the second operand points, as a store would
			auto pointer = operand(1);
			auto pointerType = builder.reverseLookupType(builder.lookupResultType(pointer));
			if (!pointerType || pointerType->backingType != Type::BackingType::Pointer) {
				throw ImpossibleResultID("sincos's second operand is not a pointer");
			}
			bool logical = isLogicalStorageClass(pointerType->pointerStorageClass);
			LayoutFreeScope layoutFree(logical);
			auto storePointerType = builder.declareType(Type(Type::PointerTag {}, pointerType->pointerStorageClass, type, 8));
			if (storePointerType != builder.lookupResultType(pointer)) {
				if (logical) {
					pointer = descendToFirstElement(builder, pointer, builder.reverseLookupType(storePointerType)->targetType);
					if (storePointerType != builder.lookupResultType(pointer)) {
						throw ImpossibleResultID("sincos stores its cosine into a local object of another type");
					}
				} else {
					pointer = builder.encodeBitcast(storePointerType, pointer);
					builder.setResultType(pointer, storePointerType);
				}
			}
			auto alignment = logical ? 0 : builder.reverseLookupType(type)->alignment;
			builder.encodeStore(pointer, builder.encodeGLSLOp(GLSLOpcode::Cos, type, { operand(0) }), alignment);
			resID = builder.encodeGLSLOp(GLSLOpcode::Sin, type, { operand(0) });
			return true;
		}

		auto info = *builder.reverseLookupType(type);
		bool vector = info.backingType == Type::BackingType::Vector;
		auto width = (vector ? *builder.reverseLookupType(info.targetType) : info).scalarWidth;
		auto withLanes = [&](ResultID scalar) {
			return vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, scalar)) : scalar;
		};
		auto boolType = withLanes(builder.declareType(Type(Type::BooleanTag {})));
		auto choose = [&](ResultID condition, ResultID a, ResultID b, ResultID resultType) {
			return builder.encodeOp(Opcode::Select, resultType, { condition, a, b });
		};

		if (fn == "ldexp") {
			// GLSL.std.450's Ldexp is undefined for exponents beyond those of normal numbers, although e.g.
			// ldexp(0x1p-20f, 129) is a normal number. Multiply by powers of two built from their exponent bits instead.
			// Half is scaled as float in one multiplication. For float, an exponent beyond the normal range is split
			// into three of the same sign, after clamping it to where the result is zero or infinite anyway. The
			// result is rounded once (unless the driver reassociates the multiplications, which Vulkan allows): by a
			// single multiplication, or for a small result, by a final one by 2^-64 that the others keep normal.
			if (width != 16 && width != 32) {
				return false;
			}
			auto floatType = withLanes(builder.declareType(Type(Type::FloatTag {}, 32)));
			auto x = width == 16 ? builder.encodeFConvert(floatType, operand(0)) : operand(0);
			auto exponentType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 1)));
			auto constant = [&](int64_t value) { return integerConstantOfType(builder, exponentType, value); };
			auto power = [&](ResultID n) {
				// 2^n, for -126 <= n <= 127
				auto bits = builder.encodeArithBinop(Opcode::ShiftLeftLogical, exponentType, builder.encodeArithBinop(Opcode::IAdd, exponentType, n, constant(127)), constant(23));
				return builder.encodeBitcast(floatType, bits);
			};
			auto exponent = operand(1);
			if (width == 16) {
				// any half scaled by 2^-126 is rounded to zero, and by 2^127 to infinity
				auto clamped = builder.encodeGLSLOp(GLSLOpcode::SClamp, exponentType, { exponent, constant(-126), constant(127) });
				resID = builder.encodeFConvert(type, builder.encodeArithBinop(Opcode::FMul, floatType, x, power(clamped)));
				return true;
			}
			auto clamped = builder.encodeGLSLOp(GLSLOpcode::SClamp, exponentType, { exponent, constant(-378), constant(381) });
			auto normal = builder.encodeOp(Opcode::LogicalAnd, boolType, {
				builder.encodeOp(Opcode::SGreaterThanEqual, boolType, { clamped, constant(-126) }),
				builder.encodeOp(Opcode::SLessThanEqual, boolType, { clamped, constant(127) }),
			});
			auto tiny = builder.encodeOp(Opcode::SLessThan, boolType, { clamped, constant(-126) });
			auto scaled = choose(tiny, builder.encodeArithBinop(Opcode::IAdd, exponentType, clamped, constant(64)), clamped, exponentType);
			auto first = choose(normal, clamped, builder.encodeArithBinop(Opcode::SDiv, exponentType, scaled, constant(3)), exponentType);
			auto rest = builder.encodeArithBinop(Opcode::ISub, exponentType, scaled, first);
			rest = choose(normal, constant(0), rest, exponentType);
			auto second = builder.encodeArithBinop(Opcode::SDiv, exponentType, rest, constant(2));
			auto third = builder.encodeArithBinop(Opcode::ISub, exponentType, rest, second);
			auto last = choose(tiny, constant(-64), constant(0), exponentType);
			for (auto n: { first, second, third, last }) {
				x = builder.encodeArithBinop(Opcode::FMul, floatType, x, power(n));
			}
			resID = x;
			return true;
		}

		if (fn == "nextafter") {
			// the neighbour of x towards y, decided on the bits, since comparisons may flush subnormals: y if they're
			// equal or both zeros, a NaN if either is one, from a zero the smallest subnormal with the sign of y, and
			// otherwise x's bits plus one if y is further from zero on the same side, or minus one
			auto bitsType = withLanes(builder.declareType(Type(Type::IntegerTag {}, width, false)));
			auto bitsConstant = [&](uint64_t value) { return integerConstantOfType(builder, bitsType, static_cast<int64_t>(value)); };
			auto signMask = bitsConstant(uint64_t(1) << (width - 1));
			auto magnitudeMask = bitsConstant((uint64_t(1) << (width - 1)) - 1);
			auto infinity = bitsConstant(width == 16 ? 0x7c00 : (width == 32 ? 0x7f800000 : 0x7ff0000000000000));
			auto x = operand(0), y = operand(1);
			auto xBits = builder.encodeBitcast(bitsType, x), yBits = builder.encodeBitcast(bitsType, y);
			auto xMagnitude = builder.encodeArithBinop(Opcode::BitwiseAnd, bitsType, xBits, magnitudeMask);
			auto yMagnitude = builder.encodeArithBinop(Opcode::BitwiseAnd, bitsType, yBits, magnitudeMask);
			auto ySign = builder.encodeArithBinop(Opcode::BitwiseAnd, bitsType, yBits, signMask);
			auto sameSign = builder.encodeOp(Opcode::IEqual, boolType, { builder.encodeArithBinop(Opcode::BitwiseAnd, bitsType, xBits, signMask), ySign });
			auto away = builder.encodeOp(Opcode::LogicalAnd, boolType, { sameSign, builder.encodeOp(Opcode::UGreaterThan, boolType, { yMagnitude, xMagnitude }) });
			auto one = bitsConstant(1);
			auto bits = choose(away, builder.encodeArithBinop(Opcode::IAdd, bitsType, xBits, one), builder.encodeArithBinop(Opcode::ISub, bitsType, xBits, one), bitsType);
			bits = choose(builder.encodeOp(Opcode::IEqual, boolType, { xMagnitude, bitsConstant(0) }), builder.encodeArithBinop(Opcode::BitwiseOr, bitsType, ySign, one), bits, bitsType);
			auto equal = builder.encodeOp(Opcode::LogicalOr, boolType, {
				builder.encodeOp(Opcode::IEqual, boolType, { xBits, yBits }),
				builder.encodeOp(Opcode::IEqual, boolType, { builder.encodeArithBinop(Opcode::BitwiseOr, bitsType, xMagnitude, yMagnitude), bitsConstant(0) }),
			});
			bits = choose(equal, yBits, bits, bitsType);
			bits = choose(builder.encodeOp(Opcode::UGreaterThan, boolType, { yMagnitude, infinity }), yBits, bits, bitsType);
			bits = choose(builder.encodeOp(Opcode::UGreaterThan, boolType, { xMagnitude, infinity }), xBits, bits, bitsType);
			resID = builder.encodeBitcast(type, bits);
			return true;
		}

		if (fn == "atanh") {
			// GLSL.std.450's Atanh is undefined at ±1, where atanh has its poles
			auto x = operand(0);
			auto pole = builder.encodeOp(Opcode::FOrdEqual, boolType, { builder.encodeGLSLOp(GLSLOpcode::FAbs, type, { x }), floatConstantOfType(builder, type, 1) });
			auto infinity = choose(builder.encodeOp(Opcode::FOrdGreaterThan, boolType, { x, floatConstantOfType(builder, type, 0) }), floatConstantOfType(builder, type, INFINITY), floatConstantOfType(builder, type, -INFINITY), type);
			resID = choose(pole, infinity, builder.encodeGLSLOp(GLSLOpcode::Atanh, type, { x }), type);
			return true;
		}

		if (fn == "sinpi" || fn == "cospi" || fn == "tanpi") {
			// x = k + r with k = rint(x) and |r| <= 1/2, both exact: sin(πx) = (-1)^k sin(πr), cos(πx) = (-1)^k sin(π(1/2 - |r|))
			// and tan(πx) = sin(πr) / sin(π(1/2 - |r|)). Reducing x before multiplying by π keeps the relative error small
			// near the zeros and poles. The results at the integers and half-integers, zeros, ±1 and infinities, are exact, selected
			// rather than computed, with the signs IEEE 754 gives sinPi, cosPi and tanPi. Half is computed as float.
			if (width != 16 && width != 32) {
				return false;
			}
			auto floatType = withLanes(builder.declareType(Type(Type::FloatTag {}, 32)));
			auto floatBits = withLanes(builder.declareType(Type(Type::IntegerTag {}, 32, false)));
			auto constant = [&](double value) { return floatConstantOfType(builder, floatType, value); };
			auto x = width == 16 ? builder.encodeFConvert(floatType, operand(0)) : operand(0);
			auto k = builder.encodeGLSLOp(GLSLOpcode::RoundEven, floatType, { x });
			auto r = builder.encodeArithBinop(Opcode::FSub, floatType, x, k);
			auto absR = builder.encodeGLSLOp(GLSLOpcode::FAbs, floatType, { r });
			auto halfK = builder.encodeArithBinop(Opcode::FMul, floatType, k, constant(0.5));
			auto odd = builder.encodeOp(Opcode::FOrdNotEqual, boolType, { builder.encodeGLSLOp(GLSLOpcode::Floor, floatType, { halfK }), halfK });
			auto integral = builder.encodeOp(Opcode::FOrdEqual, boolType, { r, constant(0) });
			// at the half-integers k is even, and r is ±1/2
			auto halfIntegral = builder.encodeOp(Opcode::FOrdEqual, boolType, { absR, constant(0.5) });
			auto positive = builder.encodeOp(Opcode::FOrdGreaterThan, boolType, { r, constant(0) });
			// sin(a) for |a| <= π/2. Vulkan bounds the error of Sin absolutely, and some drivers' Sin is 0 for
			// arguments close to it, so below 1/8 a Taylor polynomial gives sin(a) to well within an ulp instead.
			auto sine = [&](ResultID factor) {
				auto a = builder.encodeArithBinop(Opcode::FMul, floatType, constant(3.141592653589793), factor);
				auto square = builder.encodeArithBinop(Opcode::FMul, floatType, a, a);
				auto series = builder.encodeArithBinop(Opcode::FAdd, floatType, constant(-1.0 / 6), builder.encodeArithBinop(Opcode::FMul, floatType, square, constant(1.0 / 120)));
				auto small = builder.encodeArithBinop(Opcode::FAdd, floatType, a, builder.encodeArithBinop(Opcode::FMul, floatType, builder.encodeArithBinop(Opcode::FMul, floatType, a, square), series));
				auto isSmall = builder.encodeOp(Opcode::FOrdLessThan, boolType, { builder.encodeGLSLOp(GLSLOpcode::FAbs, floatType, { a }), constant(0.125) });
				return choose(isSmall, small, builder.encodeGLSLOp(GLSLOpcode::Sin, floatType, { a }), floatType);
			};
			auto sinR = sine(r);
			auto cosR = sine(builder.encodeArithBinop(Opcode::FSub, floatType, constant(0.5), absR));
			auto negateIfOdd = [&](ResultID value) {
				return choose(odd, builder.encodeOp(Opcode::FNegate, floatType, { value }), value, floatType);
			};
			// a zero with the sign of x, from its sign bit, since Vulkan doesn't keep the signs of zeros in arithmetic
			auto signMask = integerConstantOfType(builder, floatBits, 0x80000000);
			auto signOfX = builder.encodeArithBinop(Opcode::BitwiseAnd, floatBits, builder.encodeBitcast(floatBits, x), signMask);

			if (fn == "sinpi") {
				resID = choose(halfIntegral, negateIfOdd(choose(positive, constant(1), constant(-1), floatType)), negateIfOdd(sinR), floatType);
				resID = choose(integral, builder.encodeBitcast(floatType, signOfX), resID, floatType);
			} else if (fn == "cospi") {
				resID = choose(halfIntegral, constant(0), negateIfOdd(cosR), floatType);
				resID = choose(integral, negateIfOdd(constant(1)), resID, floatType);
			} else {
				resID = choose(halfIntegral, choose(positive, constant(INFINITY), constant(-INFINITY), floatType), builder.encodeArithBinop(Opcode::FDiv, floatType, sinR, cosR), floatType);
				// tan(πn) is sin(πn) / cos(πn): a zero with the sign of x, flipped for odd n
				auto zeroBits = choose(odd, builder.encodeArithBinop(Opcode::BitwiseXor, floatBits, signOfX, signMask), signOfX, floatBits);
				resID = choose(integral, builder.encodeBitcast(floatType, zeroBits), resID, floatType);
			}
			// The functions of an infinity are NaN. The arithmetic above gives NaN for it too (inf - inf), but Vulkan does not
			// require a shader to preserve infinities and NaNs without SignedZeroInfNanPreserve, and some drivers then fold
			// that to a number, so select the NaN by the bits of x instead.
			auto isInfinity = builder.encodeOp(Opcode::IEqual, boolType, { builder.encodeArithBinop(Opcode::BitwiseAnd, floatBits, builder.encodeBitcast(floatBits, x), integerConstantOfType(builder, floatBits, 0x7fffffff)), integerConstantOfType(builder, floatBits, 0x7f800000) });
			resID = choose(isInfinity, builder.encodeBitcast(floatType, integerConstantOfType(builder, floatBits, 0x7fc00000)), resID, floatType);
			if (width == 16) {
				resID = builder.encodeFConvert(type, resID);
			}
			return true;
		}
		if (fn == "dfdx" || fn == "dfdy" || fn == "fwidth") {
			// SPIR-V has derivatives of 32-bit floats only, so a half is differentiated as a float
			auto opcode = fn == "dfdx" ? Opcode::DPdx : (fn == "dfdy" ? Opcode::DPdy : Opcode::Fwidth);
			if (width == 16) {
				auto floatType = withLanes(builder.declareType(Type(Type::FloatTag {}, 32)));
				resID = builder.encodeFConvert(type, builder.encodeOp(opcode, floatType, { builder.encodeFConvert(floatType, operand(0)) }));
			} else {
				resID = builder.encodeOp(opcode, type, { operand(0) });
			}
			return true;
		}
		return false;
	}

	// boolean vector reductions: air.all.v2i1, air.any.v4i1
	if (parts.size() == 3 && (fn == "all" || fn == "any")) {
		resID = builder.encodeOp(fn == "all" ? Opcode::All : Opcode::Any, type, { operand(0) });
		return true;
	}

	// bit functions: air.<fn>.<type>
	if (parts.size() == 3 && (fn == "popcount" || fn == "clz" || fn == "ctz" || fn == "reverse_bits" || fn == "rotate")) {
		auto info = *builder.reverseLookupType(type);
		bool vector = info.backingType == Type::BackingType::Vector;
		auto scalar = vector ? *builder.reverseLookupType(info.targetType) : info;
		auto unsignedType = integerTypeWithSign(builder, type, false);
		auto fromUnsigned = [&](ResultID value) {
			return unsignedType == type ? value : builder.encodeBitcast(type, value);
		};
		auto argument = operand(0);
		if (fn == "rotate") {
			// rotate left by n (modulo the width): the bits shifted out come back in on the right
			auto mask = integerConstantOfType(builder, type, scalar.scalarWidth - 1);
			auto width = integerConstantOfType(builder, type, scalar.scalarWidth);
			auto left = builder.encodeArithBinop(Opcode::BitwiseAnd, type, operand(1), mask);
			auto right = builder.encodeArithBinop(Opcode::BitwiseAnd, type, builder.encodeArithBinop(Opcode::ISub, type, width, left), mask);
			auto shifted = builder.encodeArithBinop(Opcode::ShiftLeftLogical, type, argument, left);
			resID = builder.encodeArithBinop(Opcode::BitwiseOr, type, shifted, builder.encodeArithBinop(Opcode::ShiftRightLogical, type, argument, right));
			// a rotation by zero shifts right by the full width, which is undefined: select the input then
			auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
			auto boolType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
			auto none = builder.encodeOp(Opcode::IEqual, boolType, { left, integerConstantOfType(builder, type, 0) });
			resID = builder.encodeOp(Opcode::Select, type, { none, argument, resID });
		} else {
			resID = fromUnsigned(encodeBitCount(builder, fn, unsignedType, builder.encodeBitcast(unsignedType, argument)));
		}
		return true;
	}

	// integer functions: air.<fn>.<s|u>.<type>
	if (parts.size() == 4 && (parts[2] == "s" || parts[2] == "u")) {
		bool isSigned = parts[2] == "s";

		if (fn == "min" || fn == "max") {
			auto opcode = fn == "min" ? (isSigned ? GLSLOpcode::SMin : GLSLOpcode::UMin) : (isSigned ? GLSLOpcode::SMax : GLSLOpcode::UMax);
			resID = builder.encodeGLSLOp(opcode, type, { operand(0), operand(1) });
			return true;
		}
		if (fn == "clamp") {
			resID = builder.encodeGLSLOp(isSigned ? GLSLOpcode::SClamp : GLSLOpcode::UClamp, type, { operand(0), operand(1), operand(2) });
			return true;
		}
		if (fn == "min3" || fn == "max3" || fn == "median3") {
			auto min = [&](ResultID a, ResultID b) { return builder.encodeGLSLOp(isSigned ? GLSLOpcode::SMin : GLSLOpcode::UMin, type, { a, b }); };
			auto max = [&](ResultID a, ResultID b) { return builder.encodeGLSLOp(isSigned ? GLSLOpcode::SMax : GLSLOpcode::UMax, type, { a, b }); };
			auto x = operand(0), y = operand(1), z = operand(2);
			if (fn == "min3") {
				resID = min(x, min(y, z));
			} else if (fn == "max3") {
				resID = max(x, max(y, z));
			} else {
				resID = max(min(x, y), min(max(x, y), z));
			}
			return true;
		}
		if (fn == "insert_bits") {
			// (base, insert, offset, count)
			resID = builder.encodeOp(Opcode::BitFieldInsert, type, { operand(0), operand(1), operand(2), operand(3) });
			return true;
		}
		if (fn == "extract_bits") {
			// (value, offset, count)
			resID = builder.encodeOp(isSigned ? Opcode::BitFieldSExtract : Opcode::BitFieldUExtract, type, { operand(0), operand(1), operand(2) });
			return true;
		}
		if (fn == "mul_hi") {
			// the high half of the double-width product: the second member of OpUMulExtended's pair
			// OpUMulExtended works on unsigned integers, and LLVM's integer types carry no sign
			auto info = *builder.reverseLookupType(type);
			auto operandType = isSigned ? type : integerTypeWithSign(builder, type, false);
			auto operandInfo = *builder.reverseLookupType(operandType);
			auto typedOperand = [&](size_t index) { return operandType == type ? operand(index) : builder.encodeBitcast(operandType, operand(index)); };
			LayoutFreeScope layoutFree(true);
			auto pair = builder.declareType(Type(Type::StructureTag {}, { Type::Member { operandType, 0, {} }, Type::Member { operandType, operandInfo.size, {} } }, info.size * 2, info.alignment));
			auto product = builder.encodeOp(isSigned ? Opcode::SMulExtended : Opcode::UMulExtended, pair, { typedOperand(0), typedOperand(1) });
			resID = builder.encodeCompositeExtract(operandType, product, { 1 });
			if (operandType != type) {
				resID = builder.encodeBitcast(type, resID);
			}
			return true;
		}
		if (fn == "hadd" || fn == "rhadd") {
			// These forms avoid the overflow of x + y while keeping the signed shift's rounding direction.
			auto difference = builder.encodeArithBinop(Opcode::BitwiseXor, type, operand(0), operand(1));
			auto half = builder.encodeArithBinop(isSigned ? Opcode::ShiftRightArithmetic : Opcode::ShiftRightLogical,
				type, difference, integerConstantOfType(builder, type, 1));
			resID = fn == "hadd"
				? builder.encodeArithBinop(Opcode::IAdd, type,
					builder.encodeArithBinop(Opcode::BitwiseAnd, type, operand(0), operand(1)), half)
				: builder.encodeArithBinop(Opcode::ISub, type,
					builder.encodeArithBinop(Opcode::BitwiseOr, type, operand(0), operand(1)), half);
			return true;
		}
		if (fn == "mul24" || fn == "mad24") {
			auto info = *builder.reverseLookupType(type);
			auto scalar = info.backingType == Type::BackingType::Vector ? *builder.reverseLookupType(info.targetType) : info;
			if (scalar.scalarWidth != 32) {
				return false;
			}
			auto low24 = [&](ResultID value) {
				if (!isSigned) {
					return builder.encodeArithBinop(Opcode::BitwiseAnd, type, value, integerConstantOfType(builder, type, 0xffffff));
				}
				auto shifted = builder.encodeArithBinop(Opcode::ShiftLeftLogical, type, value, integerConstantOfType(builder, type, 8));
				return builder.encodeArithBinop(Opcode::ShiftRightArithmetic, type, shifted, integerConstantOfType(builder, type, 8));
			};
			resID = builder.encodeArithBinop(Opcode::IMul, type, low24(operand(0)), low24(operand(1)));
			if (fn == "mad24") {
				resID = builder.encodeArithBinop(Opcode::IAdd, type, resID, operand(2));
			}
			return true;
		}
		if (fn == "mad_hi" || fn == "mad_sat") {
			auto info = *builder.reverseLookupType(type);
			auto scalar = info.backingType == Type::BackingType::Vector ? *builder.reverseLookupType(info.targetType) : info;
			auto operandType = isSigned ? type : integerTypeWithSign(builder, type, false);
			auto operandInfo = *builder.reverseLookupType(operandType);
			auto typed = [&](ResultID value) { return operandType == type ? value : builder.encodeBitcast(operandType, value); };
			LayoutFreeScope layoutFree(true);
			auto pair = builder.declareType(Type(Type::StructureTag {}, {
				Type::Member { operandType, 0, {} }, Type::Member { operandType, operandInfo.size, {} },
			}, info.size * 2, info.alignment));
			auto product = builder.encodeOp(isSigned ? Opcode::SMulExtended : Opcode::UMulExtended, pair,
				{ typed(operand(0)), typed(operand(1)) });
			auto low = builder.encodeCompositeExtract(operandType, product, { 0 });
			auto high = builder.encodeCompositeExtract(operandType, product, { 1 });
			if (fn == "mad_hi") {
				auto result = builder.encodeArithBinop(Opcode::IAdd, operandType, high, typed(operand(2)));
				resID = operandType == type ? result : builder.encodeBitcast(type, result);
				return true;
			}

			auto addend = typed(operand(2));
			auto sum = builder.encodeArithBinop(Opcode::IAdd, operandType, low, addend);
			auto unsignedType = integerTypeWithSign(builder, operandType, false);
			auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
			auto boolType = info.backingType == Type::BackingType::Vector
				? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
			auto carry = builder.encodeOp(Opcode::ULessThan, boolType,
				{ builder.encodeBitcast(unsignedType, sum), builder.encodeBitcast(unsignedType, low) });
			auto carryValue = builder.encodeOp(Opcode::Select, operandType,
				{ carry, integerConstantOfType(builder, operandType, 1), integerConstantOfType(builder, operandType, 0) });
			auto addendHigh = isSigned
				? builder.encodeArithBinop(Opcode::ShiftRightArithmetic, operandType, addend,
					integerConstantOfType(builder, operandType, scalar.scalarWidth - 1))
				: integerConstantOfType(builder, operandType, 0);
			auto highSum = builder.encodeArithBinop(Opcode::IAdd, operandType,
				builder.encodeArithBinop(Opcode::IAdd, operandType, high, addendHigh), carryValue);
			auto expectedHigh = isSigned
				? builder.encodeArithBinop(Opcode::ShiftRightArithmetic, operandType, sum,
					integerConstantOfType(builder, operandType, scalar.scalarWidth - 1))
				: integerConstantOfType(builder, operandType, 0);
			auto overflow = builder.encodeOp(Opcode::INotEqual, boolType, { highSum, expectedHigh });
			ResultID saturated;
			if (isSigned) {
				auto negative = builder.encodeOp(Opcode::SLessThan, boolType,
					{ highSum, integerConstantOfType(builder, operandType, 0) });
				uint64_t sign = uint64_t(1) << (scalar.scalarWidth - 1);
				saturated = builder.encodeOp(Opcode::Select, operandType, { negative,
					integerConstantOfType(builder, operandType, static_cast<int64_t>(sign)),
					integerConstantOfType(builder, operandType, static_cast<int64_t>(sign - 1)) });
			} else {
				saturated = integerConstantOfType(builder, operandType,
					static_cast<int64_t>(scalar.scalarWidth == 64 ? ~uint64_t(0) : (uint64_t(1) << scalar.scalarWidth) - 1));
			}
			auto result = builder.encodeOp(Opcode::Select, operandType, { overflow, saturated, sum });
			resID = operandType == type ? result : builder.encodeBitcast(type, result);
			return true;
		}
		if (fn == "abs_diff") {
			resID = encodeAbsoluteDifference(builder, type, isSigned, operand(0), operand(1));
			return true;
		}
		if (fn == "add_sat" || fn == "sub_sat") {
			resID = encodeSaturatingAddSub(builder, type, isSigned, fn == "sub_sat", operand(0), operand(1));
			return true;
		}
		if (fn == "abs") {
			// the absolute value of an unsigned number is the number itself
			resID = isSigned ? builder.encodeGLSLOp(GLSLOpcode::SAbs, type, { operand(0) }) : operand(0);
			return true;
		}
		return false;
	}

	// conversions: air.convert.<destination kind>.<destination type>.<source kind>.<source type>
	if (parts.size() == 6 && fn == "convert") {
		if (DynamicLLVM::LLVMGetNumOperands(inst) != 2) {
			return false;
		}
		auto dstKind = parts[2];
		auto dstType = parts[3];
		auto srcKind = parts[4];
		auto srcType = parts[5];
		auto argument = operand(0);
		auto argumentType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0)));

		auto isBoolType = [](std::string_view typeName) {
			return typeName == "i1"
				|| (typeName.size() == 4 && typeName[0] == 'v' && typeName[1] >= '2' && typeName[1] <= '4' && typeName.substr(2) == "i1");
		};
		bool srcIsBool = isBoolType(srcType);
		bool dstIsBool = isBoolType(dstType);

		if (srcIsBool && dstIsBool) {
			if (argumentType != type) {
				return false;
			}
			resID = argument;
			return true;
		}

		if (srcIsBool) {
			// a boolean becomes 1 or 0
			auto one = dstKind == "f" ? floatConstantOfType(builder, type, 1) : integerConstantOfType(builder, type, 1);
			auto zero = dstKind == "f" ? floatConstantOfType(builder, type, 0) : integerConstantOfType(builder, type, 0);
			resID = builder.encodeOp(Opcode::Select, type, { argument, one, zero });
			return true;
		}

		if (dstIsBool) {
			if (dstKind != "u" && dstKind != "s") {
				return false;
			}
			auto dstTypeInfo = builder.reverseLookupType(type);
			auto srcTypeInfo = builder.reverseLookupType(argumentType);
			if (!dstTypeInfo || !srcTypeInfo) {
				return false;
			}
			size_t dstLanes = dstTypeInfo->backingType == Type::BackingType::Vector ? dstTypeInfo->entryCount : 1;
			size_t srcLanes = srcTypeInfo->backingType == Type::BackingType::Vector ? srcTypeInfo->entryCount : 1;
			auto dstElem = dstTypeInfo->backingType == Type::BackingType::Vector ? builder.reverseLookupType(dstTypeInfo->targetType) : dstTypeInfo;
			auto srcElem = srcTypeInfo->backingType == Type::BackingType::Vector ? builder.reverseLookupType(srcTypeInfo->targetType) : srcTypeInfo;
			if (!dstElem || !srcElem || dstElem->backingType != Type::BackingType::Boolean || dstLanes != srcLanes) {
				return false;
			}
			// a conversion to a boolean is a comparison with zero (a NaN is not zero, as in C++)
			if (srcKind == "f") {
				if (srcElem->backingType != Type::BackingType::FloatingPoint) {
					return false;
				}
				resID = builder.encodeOp(Opcode::FUnordNotEqual, type, { argument, floatConstantOfType(builder, argumentType, 0) });
			} else if (srcKind == "s" || srcKind == "u") {
				if (srcElem->backingType != Type::BackingType::Integer) {
					return false;
				}
				resID = builder.encodeOp(Opcode::INotEqual, type, { argument, integerConstantOfType(builder, argumentType, 0) });
			} else {
				return false;
			}
			return true;
		}

		if (dstKind == "f" && srcKind == "s") {
			resID = builder.encodeOp(Opcode::ConvertSToF, type, { argument });
		} else if (dstKind == "f" && srcKind == "u") {
			resID = builder.encodeOp(Opcode::ConvertUToF, type, { builder.encodeBitcast(integerTypeWithSign(builder, argumentType, false), argument) });
		} else if (dstKind == "s" && srcKind == "f") {
			resID = builder.encodeOp(Opcode::ConvertFToS, type, { argument });
		} else if (dstKind == "u" && srcKind == "f") {
			resID = encodeUnsignedResultOp(builder, Opcode::ConvertFToU, type, { argument });
		} else if (dstKind == "f" && srcKind == "f") {
			resID = (dstType == srcType) ? argument : builder.encodeFConvert(type, argument);
		} else if ((dstKind == "s" || dstKind == "u") && (srcKind == "s" || srcKind == "u")) {
			if (dstType == srcType) {
				resID = argument;
			} else if (srcKind == "s") {
				resID = builder.encodeOp(Opcode::SConvert, type, { argument });
			} else {
				resID = encodeUnsignedResultOp(builder, Opcode::UConvert, type, { argument });
			}
		} else {
			return false;
		}
		return true;
	}

	// The normalized RGB formats that GLSL.std.450 does not provide.
	if (fn == "unpack" && parts.size() == 5 && parts[2] == "unorm"
		&& (parts[3] == "rgb10a2" || parts[3] == "rgb565")) {
		if (DynamicLLVM::LLVMGetNumArgOperands(inst) != 1) return false;
		auto f32 = builder.declareType(Type(Type::FloatTag {}, 32));
		auto u32 = builder.declareType(Type(Type::IntegerTag {}, 32, false));
		auto packed = operand(0);
		auto packedType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0)));
		if (packedType != u32) {
			packed = builder.reverseLookupType(packedType)->size == builder.reverseLookupType(u32)->size
				? builder.encodeBitcast(u32, packed) : builder.encodeUConvert(u32, packed);
		}
		std::vector<unsigned> widths = parts[3] == "rgb10a2"
			? std::vector<unsigned>{ 10, 10, 10, 2 } : std::vector<unsigned>{ 5, 6, 5 };
		std::vector<ResultID> values;
		unsigned shift = 0;
		for (auto width: widths) {
			auto bits = builder.encodeArithBinop(Opcode::BitwiseAnd, u32,
				builder.encodeArithBinop(Opcode::ShiftRightLogical, u32, packed, builder.declareConstantScalar<uint32_t>(shift)),
				builder.declareConstantScalar<uint32_t>((1u << width) - 1));
			auto value = builder.encodeOp(Opcode::ConvertUToF, f32, { bits });
			values.push_back(builder.encodeArithBinop(Opcode::FDiv, f32, value,
				builder.declareConstantScalar<float>(static_cast<float>((1u << width) - 1))));
			shift += width;
		}
		auto unpackedType = builder.declareType(Type(Type::VectorTag {}, widths.size(), f32));
		auto unpacked = builder.encodeOp(Opcode::CompositeConstruct, unpackedType, values);
		// Force the half rounding before a later conversion back to float.
		if (type != unpackedType) {
			unpacked = builder.encodeOp(Opcode::QuantizeToF16, unpackedType, { unpacked });
		}
		resID = type == unpackedType ? unpacked : builder.encodeFConvert(type, unpacked);
		return true;
	}

	if (fn == "pack" && parts.size() == 5 && parts[2] == "unorm"
		&& (parts[3] == "rgb10a2" || parts[3] == "rgb565")) {
		if (DynamicLLVM::LLVMGetNumArgOperands(inst) != 1) return false;
		auto f32 = builder.declareType(Type(Type::FloatTag {}, 32));
		auto u32 = builder.declareType(Type(Type::IntegerTag {}, 32, false));
		auto source = operand(0);
		// Constants from imageblock pixel conversions may have no recorded result type.
		auto sourceType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0)));
		auto sourceInfo = builder.reverseLookupType(sourceType);
		std::vector<unsigned> widths = parts[3] == "rgb10a2"
			? std::vector<unsigned>{ 10, 10, 10, 2 } : std::vector<unsigned>{ 5, 6, 5 };
		if (!sourceInfo || sourceInfo->backingType != Type::BackingType::Vector || sourceInfo->entryCount != widths.size()) {
			return false;
		}
		auto componentInfo = builder.reverseLookupType(sourceInfo->targetType);
		if (!componentInfo || componentInfo->backingType != Type::BackingType::FloatingPoint) {
			return false;
		}
		auto boolean = builder.declareType(Type(Type::BooleanTag {}));
		auto zero = builder.declareConstantScalar<float>(0);
		auto one = builder.declareConstantScalar<float>(1);
		auto packed = builder.declareConstantScalar<uint32_t>(0);
		unsigned shift = 0;
		for (uint32_t lane = 0; lane < widths.size(); ++lane) {
			auto value = builder.encodeCompositeExtract(sourceInfo->targetType, source, { lane });
			if (componentInfo->scalarWidth != 32) {
				value = builder.encodeFConvert(f32, value);
				value = builder.encodeOp(Opcode::QuantizeToF16, f32, { value });
			}
			value = builder.encodeOp(Opcode::Select, f32,
				{ builder.encodeOp(Opcode::IsNan, boolean, { value }), zero, value });
			value = builder.encodeGLSLOp(GLSLOpcode::FClamp, f32, { value, zero, one });
			auto maximum = (1u << widths[lane]) - 1;
			value = builder.encodeArithBinop(Opcode::FMul, f32, value,
				builder.declareConstantScalar<float>(static_cast<float>(maximum)));
			value = builder.encodeGLSLOp(GLSLOpcode::RoundEven, f32, { value });
			auto bits = builder.encodeOp(Opcode::ConvertFToU, u32, { value });
			if (shift) {
				bits = builder.encodeArithBinop(Opcode::ShiftLeftLogical, u32, bits,
					builder.declareConstantScalar<uint32_t>(shift));
			}
			packed = builder.encodeArithBinop(Opcode::BitwiseOr, u32, packed, bits);
			shift += widths[lane];
		}
		if (type == u32) {
			resID = packed;
		} else if (builder.reverseLookupType(type)->size == builder.reverseLookupType(u32)->size) {
			resID = builder.encodeBitcast(type, packed);
		} else {
			resID = builder.encodeUConvert(type, packed);
		}
		return true;
	}

	// QUIRK: AIR spells these pixel conversions as pack/unpack calls on the stored word.
	// Evidence: ibtypes compiler fixture. Test: explicit-imageblock read-back.
	if ((fn == "pack" || fn == "unpack") && (parts.size() == 4 || parts.size() == 5)) {
		auto packing = std::string(parts[2]);
		if (parts.size() == 5) packing += "." + std::string(parts[3]);
		const bool pixelSrgb = fn == "unpack" && packing == "srgba8unorm";
		auto format = pixelSrgb ? Iridium::findPixelFormat(packing) : Iridium::findPixelPacking(packing);
		if (!format || DynamicLLVM::LLVMGetNumArgOperands(inst) != 1) return false;

		bool pack = fn == "pack";
		auto inputLLVM = DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0));
		auto outputLLVM = DynamicLLVM::LLVMTypeOf(inst);
		auto word = pack ? outputLLVM : inputLLVM;
		auto samples = pack ? inputLLVM : outputLLVM;
		auto expected = format->channels == 1 ? std::string()
			: "v" + std::to_string(format->channels);
		auto token = airTypeToken(samples);
		if (DynamicLLVM::LLVMGetTypeKind(word) != LLVMIntegerTypeKind
			|| DynamicLLVM::LLVMGetIntTypeWidth(word) != format->wordBits
			|| token != parts.back() || (token != expected + "f16" && token != expected + "f32")) {
			return false;
		}
		if (pack) {
			if (auto packed = foldSnormPack(*format, DynamicLLVM::LLVMGetOperand(inst, 0))) {
				resID = integerConstantOfType(builder, type, *packed);
				return true;
			}
		}
		resID = Iridium::encodePixelPacking(builder, *format, pack, operand(0),
			llvmTypeToSPIRVType(builder, inputLLVM), type, pixelSrgb);
		return true;
	}

	return false;
}

// The LLVM arithmetic intrinsics with an overflow check, llvm.<s|u><add|sub|mul>.with.overflow.<type>: a
// structure of the wrapped result and whether the operation overflowed. Returns false when `name` is not one of them.
static bool translateOverflowIntrinsic(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;

	auto parts = splitAirName(name);
	// llvm.[us](add|sub).sat.<type>: the saturating forms
	if (parts.size() == 4 && parts[0] == "llvm" && parts[2] == "sat"
		&& (parts[1] == "uadd" || parts[1] == "usub" || parts[1] == "sadd" || parts[1] == "ssub")) {
		auto lhs = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
		auto rhs = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1));
		resID = encodeSaturatingAddSub(builder, type, parts[1][0] == 's', parts[1].substr(1) == "sub", lhs, rhs);
		return true;
	}
	if (parts.size() != 5 || parts[0] != "llvm" || parts[2] != "with" || parts[3] != "overflow") {
		return false;
	}
	auto operation = parts[1];
	if (operation.size() != 4 || (operation[0] != 's' && operation[0] != 'u')) {
		return false;
	}
	bool isSigned = operation[0] == 's';
	operation.remove_prefix(1);
	if (operation != "add" && operation != "sub" && operation != "mul") {
		return false;
	}

	auto members = builder.reverseLookupType(type)->structureMembers;
	auto valueType = members[0].id;
	auto overflowType = members[1].id;
	auto valueInfo = *builder.reverseLookupType(valueType);
	auto scalarInfo = valueInfo.backingType == Type::BackingType::Vector ? *builder.reverseLookupType(valueInfo.targetType) : valueInfo;
	if (scalarInfo.backingType != Type::BackingType::Integer) {
		// i1, a SPIR-V boolean
		return false;
	}
	auto width = scalarInfo.scalarWidth;
	auto lhs = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
	auto rhs = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1));
	auto zero = integerConstantOfType(builder, valueType, 0);

	ResultID value;
	ResultID overflow;
	if (operation == "mul") {
		// the double-width product: it fits when the high half is zero (unsigned) or the sign extension of the low half (signed)
		auto operandType = isSigned ? valueType : integerTypeWithSign(builder, valueType, false);
		auto operandInfo = *builder.reverseLookupType(operandType);
		auto typed = [&](ResultID id) { return operandType == valueType ? id : builder.encodeBitcast(operandType, id); };
		LayoutFreeScope layoutFree(true);
		auto pair = builder.declareType(Type(Type::StructureTag {}, { Type::Member { operandType, 0, {} }, Type::Member { operandType, operandInfo.size, {} } }, valueInfo.size * 2, valueInfo.alignment));
		auto product = builder.encodeOp(isSigned ? Opcode::SMulExtended : Opcode::UMulExtended, pair, { typed(lhs), typed(rhs) });
		auto low = builder.encodeCompositeExtract(operandType, product, { 0 });
		auto high = builder.encodeCompositeExtract(operandType, product, { 1 });
		value = operandType == valueType ? low : builder.encodeBitcast(valueType, low);
		auto expected = isSigned ? builder.encodeArithBinop(Opcode::ShiftRightArithmetic, valueType, value, integerConstantOfType(builder, valueType, width - 1)) : zero;
		overflow = builder.encodeOp(Opcode::INotEqual, overflowType, { operandType == valueType ? high : builder.encodeBitcast(valueType, high), expected });
	} else if (operation == "add") {
		value = builder.encodeArithBinop(Opcode::IAdd, valueType, lhs, rhs);
		if (isSigned) {
			// the operands have the same sign, and the sum the other one
			auto both = builder.encodeArithBinop(Opcode::BitwiseAnd, valueType, builder.encodeArithBinop(Opcode::BitwiseXor, valueType, lhs, value), builder.encodeArithBinop(Opcode::BitwiseXor, valueType, rhs, value));
			overflow = builder.encodeOp(Opcode::SLessThan, overflowType, { both, zero });
		} else {
			// the sum wrapped around
			overflow = builder.encodeOp(Opcode::ULessThan, overflowType, { value, lhs });
		}
	} else {
		value = builder.encodeArithBinop(Opcode::ISub, valueType, lhs, rhs);
		if (isSigned) {
			// the operands have different signs, and the difference that of the subtrahend
			auto both = builder.encodeArithBinop(Opcode::BitwiseAnd, valueType, builder.encodeArithBinop(Opcode::BitwiseXor, valueType, lhs, rhs), builder.encodeArithBinop(Opcode::BitwiseXor, valueType, lhs, value));
			overflow = builder.encodeOp(Opcode::SLessThan, overflowType, { both, zero });
		} else {
			overflow = builder.encodeOp(Opcode::ULessThan, overflowType, { lhs, rhs });
		}
	}

	resID = builder.encodeOp(Opcode::CompositeConstruct, type, { value, overflow });
	return true;
}

// The 32-bit scalar or vector type with as many components as `type` when that is a 16-bit float or integer scalar or
// vector (an integer keeps its signedness), else ResultIDInvalid. 16-bit stage interface variables (a vertex
// function's inputs and varyings, a fragment function's inputs and color outputs) are declared with this type, and
// their values are converted where they are stored or loaded (convertInterfaceValue()): Vulkan allows 16-bit Input
// and Output variables only with the storageInputOutput16 feature, which many devices lack. Both sides of a varying are
// widened, so they still match; a vertex attribute and a color output only have to have the numeric type (float,
// signed or unsigned integer) of their format, which the wider type keeps; and lavapipe fails to compile some
// fragment shaders that have 16-bit interface variables.
static Iridium::SPIRV::ResultID widenedInterfaceType(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID type) {
	using namespace Iridium::SPIRV;
	auto info = builder.reverseLookupType(type);
	if (!info) {
		return ResultIDInvalid;
	}
	bool vector = info->backingType == Type::BackingType::Vector;
	auto component = vector ? builder.reverseLookupType(info->targetType) : info;
	if (!component || component->scalarWidth != 16) {
		return ResultIDInvalid;
	}
	ResultID wide = ResultIDInvalid;
	if (component->backingType == Type::BackingType::FloatingPoint) {
		wide = builder.declareType(Type(Type::FloatTag {}, 32));
	} else if (component->backingType == Type::BackingType::Integer) {
		wide = builder.declareType(Type(Type::IntegerTag {}, 32, component->integerIsSigned));
	} else {
		return ResultIDInvalid;
	}
	return vector ? builder.declareType(Type(Type::VectorTag {}, info->entryCount, wide)) : wide;
}

// Converts `value` between a stage interface type and its widened form (see widenedInterfaceType()): a float is
// converted, and an integer is sign-extended or truncated if its type is signed, zero-extended or truncated if not.
static Iridium::SPIRV::ResultID convertInterfaceValue(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID toType, Iridium::SPIRV::ResultID value) {
	using namespace Iridium::SPIRV;
	auto info = *builder.reverseLookupType(toType);
	auto component = info.backingType == Type::BackingType::Vector ? *builder.reverseLookupType(info.targetType) : info;
	if (component.backingType == Type::BackingType::FloatingPoint) {
		return builder.encodeFConvert(toType, value);
	}
	return builder.encodeOp(component.integerIsSigned ? Opcode::SConvert : Opcode::UConvert, toType, { value });
}

static bool translateAirInterpolant(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name,
	Iridium::SPIRV::ResultID resultType, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	constexpr std::string_view prefix = "air.interpolate_";
	if (name.substr(0, prefix.size()) != prefix) {
		return false;
	}
	auto operationEnd = name.find('_', prefix.size());
	if (operationEnd == name.npos) {
		throw ImpossibleResultID("unsupported interpolant function " + std::string(name));
	}
	auto operation = name.substr(prefix.size(), operationEnd - prefix.size());
	auto argumentCount = DynamicLLVM::LLVMGetNumOperands(inst) - 1;
	if (argumentCount < 1) {
		throw ImpossibleResultID("interpolant function has too few arguments");
	}
	auto pointer = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
	auto pointerInfo = builder.reverseLookupType(builder.lookupResultType(pointer));
	if (!pointerInfo || pointerInfo->backingType != Type::BackingType::Pointer
		|| pointerInfo->pointerStorageClass != StorageClass::Input) {
		throw ImpossibleResultID("interpolant operand is not a fragment input");
	}
	auto valueType = pointerInfo->targetType;
	{
		builder.requireCapability(Capability::InterpolationFunction);
		GLSLOpcode opcode;
		std::vector<ResultID> arguments { pointer };
		if (operation == "center") {
			// Not a plain load of the input: in a fragment function that runs for each sample, a load may be
			// evaluated at the sample's position (NVIDIA's driver does).
			opcode = GLSLOpcode::InterpolateAtOffset;
			auto f32 = builder.declareType(Type(Type::FloatTag {}, 32));
			auto zero = builder.declareConstantScalar<float>(0);
			arguments.push_back(builder.declareConstantComposite(builder.declareType(Type(Type::VectorTag {}, 2, f32)), { zero, zero }));
		} else if (operation == "centroid") {
			opcode = GLSLOpcode::InterpolateAtCentroid;
		} else if (operation == "sample") {
			if (argumentCount < 2) throw ImpossibleResultID("sample interpolation has no sample index");
			builder.requireCapability(Capability::SampleRateShading);
			opcode = GLSLOpcode::InterpolateAtSample;
			arguments.push_back(llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1)));
		} else if (operation == "offset") {
			if (argumentCount < 2) throw ImpossibleResultID("offset interpolation has no offset");
			opcode = GLSLOpcode::InterpolateAtOffset;
			auto offsetOperand = DynamicLLVM::LLVMGetOperand(inst, 1);
			auto offset = llvmValueToResultID(builder, offsetOperand);
			auto offsetType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(offsetOperand));
			// Metal measures from the upper-left pixel corner; SPIR-V measures from its centre.
			offset = builder.encodeArithBinop(Opcode::FSub, offsetType, offset,
				floatConstantOfType(builder, offsetType, 0.5));
			arguments.push_back(offset);
		} else {
			throw ImpossibleResultID("unsupported interpolant function " + std::string(name));
		}
		resID = builder.encodeGLSLOp(opcode, valueType, arguments);
	}
	if (valueType != resultType) {
		resID = convertInterfaceValue(builder, resultType, resID);
	}
	return true;
}

// The widened type of an integer stage interface variable takes its signedness from the type the AIR descriptor names
// (air.arg_type_name), since LLVM integers have none: a ushort color output is zero-extended into a uint, which is
// also the numeric type a UINT attachment needs.
static Iridium::SPIRV::ResultID signedForDescriptor(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID wideType, LLVMValueRef descriptor) {
	using namespace Iridium::SPIRV;
	auto info = *builder.reverseLookupType(wideType);
	auto component = info.backingType == Type::BackingType::Vector ? *builder.reverseLookupType(info.targetType) : info;
	if (component.backingType != Type::BackingType::Integer || !descriptor) {
		return wideType;
	}
	if (auto typeNameNode = findAIMDValue(descriptor, "air.arg_type_name")) {
		auto typeName = llvmMDStringToStringView(typeNameNode);
		bool isUnsigned = typeName.substr(0, 1) == "u";
		return integerTypeWithSign(builder, wideType, !isUnsigned);
	}
	return wideType;
}

// Converts a texel from the type an image is accessed with to the type the shader uses: half textures
// are accessed as float ones and short/ushort textures as int/uint ones (see the texture argument
// declarations), and the sign of integer texels can differ.
static Iridium::SPIRV::ResultID convertTexel(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID value, Iridium::SPIRV::ResultID fromType, Iridium::SPIRV::ResultID toType) {
	using namespace Iridium::SPIRV;
	if (fromType == toType) {
		return value;
	}
	auto lanesOf = [&](ResultID type) {
		auto info = *builder.reverseLookupType(type);
		return info.backingType == Type::BackingType::Vector ? info.entryCount : size_t(1);
	};
	auto componentTypeOf = [&](ResultID type) {
		auto info = *builder.reverseLookupType(type);
		return info.backingType == Type::BackingType::Vector ? info.targetType : type;
	};
	auto fromLanes = lanesOf(fromType);
	auto toLanes = lanesOf(toType);
	if (fromLanes != toLanes) {
		auto componentType = componentTypeOf(fromType);
		auto component = *builder.reverseLookupType(componentType);
		auto zero = component.backingType == Type::BackingType::FloatingPoint
			? floatConstantOfType(builder, componentType, 0) : integerConstantOfType(builder, componentType, 0);
		auto one = component.backingType == Type::BackingType::FloatingPoint
			? floatConstantOfType(builder, componentType, 1) : integerConstantOfType(builder, componentType, 1);
		if (toLanes == 1) {
			value = builder.encodeCompositeExtract(componentType, value, { 0 });
			fromType = componentType;
		} else {
			std::vector<uint32_t> channels;
			for (size_t channel = 0; channel < toLanes; ++channel) {
				channels.push_back(channel < fromLanes
					? (fromLanes == 1 ? value : builder.encodeCompositeExtract(componentType, value, { static_cast<uint32_t>(channel) }))
					: (channel == 3 ? one : zero));
			}
			fromType = builder.declareType(Type(Type::VectorTag {}, toLanes, componentType));
			value = builder.encodeOp(Opcode::CompositeConstruct, fromType, channels);
		}
	}
	if (fromType == toType) {
		return value;
	}
	auto componentOf = [&](ResultID type) {
		auto info = *builder.reverseLookupType(type);
		return info.backingType == Type::BackingType::Vector ? *builder.reverseLookupType(info.targetType) : info;
	};
	auto from = componentOf(fromType);
	auto to = componentOf(toType);
	if (to.backingType == Type::BackingType::FloatingPoint) {
		return builder.encodeFConvert(toType, value);
	}
	if (from.scalarWidth == to.scalarWidth) {
		return builder.encodeBitcast(toType, value);
	}
	// The wider side is the image's 32-bit sampled type, whose sign says whether the texture holds short or
	// ushort texels: those are sign- or zero-extended when written. Narrowing keeps the low bits either way.
	bool isSigned = from.scalarWidth > to.scalarWidth ? from.integerIsSigned : to.integerIsSigned;
	auto convertedType = integerTypeWithSign(builder, toType, isSigned);
	auto converted = builder.encodeOp(isSigned ? Opcode::SConvert : Opcode::UConvert, convertedType, { value });
	return convertedType == toType ? converted : builder.encodeBitcast(toType, converted);
}

// llvm.fshl(a, b, n) and llvm.fshr(a, b, n): concatenate a and b (a holding the upper bits), shift left or right by
// n modulo the width, and return the upper or the lower half. A rotation is a funnel shift of a value with itself.
static bool translateFunnelShift(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID type, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;
	bool left = name.substr(0, 10) == "llvm.fshl.";
	if (!left && name.substr(0, 10) != "llvm.fshr.") {
		return false;
	}
	auto operand = [&](unsigned index) {
		return llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, index));
	};
	auto info = *builder.reverseLookupType(type);
	bool vector = info.backingType == Type::BackingType::Vector;
	auto scalar = vector ? *builder.reverseLookupType(info.targetType) : info;
	if (scalar.backingType != Type::BackingType::Integer) {
		// i1, which is a boolean here
		return false;
	}
	auto width = scalar.scalarWidth;
	auto mask = integerConstantOfType(builder, type, width - 1);
	auto high = operand(0), low = operand(1);
	auto amount = builder.encodeArithBinop(Opcode::BitwiseAnd, type, operand(2), mask);
	// masked too, so that no lane shifts by the full width, which is undefined
	auto complement = builder.encodeArithBinop(Opcode::BitwiseAnd, type, builder.encodeArithBinop(Opcode::ISub, type, integerConstantOfType(builder, type, width), amount), mask);
	auto shiftedHigh = builder.encodeArithBinop(Opcode::ShiftLeftLogical, type, high, left ? amount : complement);
	auto shiftedLow = builder.encodeArithBinop(Opcode::ShiftRightLogical, type, low, left ? complement : amount);
	resID = builder.encodeArithBinop(Opcode::BitwiseOr, type, shiftedHigh, shiftedLow);
	// a shift by a multiple of the width returns one operand unshifted
	auto boolScalar = builder.declareType(Type(Type::BooleanTag {}));
	auto boolType = vector ? builder.declareType(Type(Type::VectorTag {}, info.entryCount, boolScalar)) : boolScalar;
	auto none = builder.encodeOp(Opcode::IEqual, boolType, { amount, integerConstantOfType(builder, type, 0) });
	resID = builder.encodeOp(Opcode::Select, type, { none, left ? high : low, resID });
	return true;
}

// Reads the components of an integer scalar or vector whose value is fixed when the shader is translated: a
// constant, or insertelement and shufflevector instructions over constants. The compiler builds a texel offset
// that way when it is assembled one component at a time, e.g. from a loop counter that unrolling has replaced
// with constants. Undefined components count as zero. Returns false for a value that is only known at run time.
static bool airConstantIntegers(LLVMValueRef value, std::vector<int64_t>& components, unsigned depth = 0) {
	// AIR comes from outside: give up on chains deeper than any offset needs instead of recursing without bound
	if (depth > 16) {
		return false;
	}
	auto type = DynamicLLVM::LLVMTypeOf(value);
	bool vector = DynamicLLVM::LLVMGetTypeKind(type) == LLVMVectorTypeKind;
	unsigned count = vector ? DynamicLLVM::LLVMGetVectorSize(type) : 1;
	if (DynamicLLVM::LLVMGetTypeKind(vector ? DynamicLLVM::LLVMGetElementType(type) : type) != LLVMIntegerTypeKind) {
		return false;
	}

	auto scalar = [](LLVMValueRef element, int64_t& result) {
		auto kind = DynamicLLVM::LLVMGetValueKind(element);
		if (kind == LLVMUndefValueValueKind || kind == LLVMPoisonValueValueKind) {
			result = 0;
			return true;
		}
		if (kind != LLVMConstantIntValueKind) {
			return false;
		}
		result = DynamicLLVM::LLVMConstIntGetSExtValue(element);
		return true;
	};

	switch (DynamicLLVM::LLVMGetValueKind(value)) {
		case LLVMConstantIntValueKind:
		case LLVMUndefValueValueKind:
		case LLVMPoisonValueValueKind: {
			// (a vector-typed ConstantInt is a splat)
			int64_t element;
			scalar(value, element);
			components.assign(count, element);
			return true;
		}

		case LLVMConstantAggregateZeroValueKind:
			components.assign(count, 0);
			return true;

		case LLVMConstantDataVectorValueKind:
		case LLVMConstantVectorValueKind: {
			bool data = DynamicLLVM::LLVMGetValueKind(value) == LLVMConstantDataVectorValueKind;
			components.resize(count);
			for (unsigned i = 0; i < count; ++i) {
				auto element = data ? DynamicLLVM::LLVMGetElementAsConstant(value, i) : DynamicLLVM::LLVMGetOperand(value, i);
				if (!scalar(element, components[i])) {
					return false;
				}
			}
			return true;
		}

		case LLVMInstructionValueKind:
			break;

		default:
			return false;
	}

	switch (DynamicLLVM::LLVMGetInstructionOpcode(value)) {
		case LLVMInsertElement: {
			auto index = DynamicLLVM::LLVMGetOperand(value, 2);
			int64_t element;
			if (!DynamicLLVM::LLVMIsAConstantInt(index) || !airConstantIntegers(DynamicLLVM::LLVMGetOperand(value, 0), components, depth + 1) || !scalar(DynamicLLVM::LLVMGetOperand(value, 1), element)) {
				return false;
			}
			auto position = DynamicLLVM::LLVMConstIntGetZExtValue(index);
			// an index past the end makes the whole result poison
			if (position >= components.size()) {
				components.assign(count, 0);
			} else {
				components[position] = element;
			}
			return true;
		}

		case LLVMShuffleVector: {
			std::vector<int64_t> first, second;
			if (!airConstantIntegers(DynamicLLVM::LLVMGetOperand(value, 0), first, depth + 1) || !airConstantIntegers(DynamicLLVM::LLVMGetOperand(value, 1), second, depth + 1)) {
				return false;
			}
			unsigned maskCount = DynamicLLVM::LLVMGetNumMaskElements(value);
			int undefinedElement = DynamicLLVM::LLVMGetUndefMaskElem();
			components.assign(maskCount, 0);
			for (unsigned i = 0; i < maskCount; ++i) {
				int selector = DynamicLLVM::LLVMGetMaskValue(value, i);
				if (selector == undefinedElement || selector < 0) {
					continue;
				}
				if (static_cast<size_t>(selector) < first.size()) {
					components[i] = first[selector];
				} else if (static_cast<size_t>(selector) - first.size() < second.size()) {
					components[i] = second[selector - first.size()];
				}
			}
			return true;
		}

		default:
			return false;
	}
}

// A texel offset as an image operand: ConstOffset with a constant when its value is fixed at translation time
// (see airConstantIntegers), otherwise nothing (`constant` is false) and the caller has to apply it itself, since
// Vulkan accepts a run-time Offset operand only on gathers, and only with an optional feature.
static Iridium::SPIRV::ResultID airTexelOffset(Iridium::SPIRV::Builder& builder, LLVMValueRef offset, bool& constant) {
	using namespace Iridium::SPIRV;
	std::vector<int64_t> components;
	constant = airConstantIntegers(offset, components);
	if (!constant) {
		return ResultIDInvalid;
	}
	std::vector<ResultID> elements;
	for (auto component: components) {
		elements.push_back(builder.declareConstantScalar<int32_t>(static_cast<int32_t>(component)));
	}
	if (elements.size() == 1) {
		return elements[0];
	}
	auto int32Type = builder.declareType(Type(Type::IntegerTag {}, 32, true));
	return builder.declareConstantComposite(builder.declareType(Type(Type::VectorTag {}, static_cast<uint32_t>(elements.size()), int32Type)), elements);
}

// Applies a texel offset that is only known at run time to sampling coordinates, by moving the coordinates by
// offset / size of `level` (an integer) in each dimension. The Metal Shading Language applies the offset to the
// texel coordinates before the address mode, as Vulkan does with ConstOffset, so this addresses the same texels
// for normalized coordinates. `coordinates` may end with an array layer, which is kept as it is.
static Iridium::SPIRV::ResultID offsetSampleCoordinates(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID image, unsigned dims, bool arrayed, Iridium::SPIRV::ResultID coordinates, Iridium::SPIRV::ResultID componentType, LLVMValueRef offsetValue, Iridium::SPIRV::ResultID level) {
	using namespace Iridium::SPIRV;
	builder.requireCapability(Capability::ImageQuery);
	auto int32Type = builder.declareType(Type(Type::IntegerTag {}, 32, true));
	unsigned count = dims + (arrayed ? 1 : 0);
	auto coordinatesType = count == 1 ? componentType : builder.declareType(Type(Type::VectorTag {}, count, componentType));

	auto offset = llvmValueToResultID(builder, offsetValue);
	auto offsetLLVMType = DynamicLLVM::LLVMTypeOf(offsetValue);
	bool offsetIsVector = DynamicLLVM::LLVMGetTypeKind(offsetLLVMType) == LLVMVectorTypeKind;
	auto offsetComponentType = llvmTypeToSPIRVType(builder, offsetIsVector ? DynamicLLVM::LLVMGetElementType(offsetLLVMType) : offsetLLVMType);

	auto sizeType = count == 1 ? int32Type : builder.declareType(Type(Type::VectorTag {}, count, int32Type));
	auto size = builder.encodeOp(Opcode::ImageQuerySizeLod, sizeType, { image, level });

	std::vector<uint32_t> components;
	for (unsigned i = 0; i < count; ++i) {
		auto coordinate = count == 1 ? coordinates : builder.encodeCompositeExtract(componentType, coordinates, { i });
		if (i < dims) {
			auto texels = count == 1 ? size : builder.encodeCompositeExtract(int32Type, size, { i });
			auto delta = offsetIsVector ? builder.encodeCompositeExtract(offsetComponentType, offset, { i }) : offset;
			auto step = builder.encodeArithBinop(Opcode::FDiv, componentType,
				builder.encodeOp(Opcode::ConvertSToF, componentType, { delta }),
				builder.encodeOp(Opcode::ConvertSToF, componentType, { texels }));
			coordinate = builder.encodeArithBinop(Opcode::FAdd, componentType, coordinate, step);
		}
		components.push_back(coordinate);
	}
	return count == 1 ? components[0] : builder.encodeOp(Opcode::CompositeConstruct, coordinatesType, components);
}

// The level whose size scales a run-time offset (see offsetSampleCoordinates): the given LOD rounded to the
// nearest level and kept within the image's levels.
static Iridium::SPIRV::ResultID offsetLevel(Iridium::SPIRV::Builder& builder, Iridium::SPIRV::ResultID image, Iridium::SPIRV::ResultID lod, Iridium::SPIRV::ResultID lodType) {
	using namespace Iridium::SPIRV;
	builder.requireCapability(Capability::ImageQuery);
	auto int32Type = builder.declareType(Type(Type::IntegerTag {}, 32, true));
	auto rounded = builder.encodeOp(Opcode::ConvertFToS, int32Type, { builder.encodeGLSLOp(GLSLOpcode::Round, lodType, { lod }) });
	auto levels = builder.encodeOp(Opcode::ImageQueryLevels, int32Type, { image });
	auto last = builder.encodeArithBinop(Opcode::ISub, int32Type, levels, builder.declareConstantScalar<int32_t>(1));
	return builder.encodeGLSLOp(GLSLOpcode::SClamp, int32Type, { rounded, builder.declareConstantScalar<int32_t>(0), last });
}

// The type name of what an argument of the type `typeName` is an array of: "texture2d<half, sample>" for
// "array<texture2d<half, sample>, 4>". Empty for a type that is no array.
static std::string_view arrayElementTypeName(std::string_view typeName) {
	constexpr std::string_view prefix = "array<";
	std::string_view element;
	while (typeName.substr(0, prefix.size()) == prefix) {
		auto comma = typeName.rfind(',');
		if (comma == typeName.npos || comma <= prefix.size()) {
			throw ImpossibleResultID("malformed array type name " + std::string(typeName));
		}
		element = typeName = typeName.substr(prefix.size(), comma - prefix.size());
	}
	return element;
}

// The function argument `pointer` points into, through any getelementptr or cast; nullptr for another pointer.
static LLVMValueRef argumentPointedInto(LLVMValueRef pointer) {
	while (true) {
		auto kind = DynamicLLVM::LLVMGetValueKind(pointer);
		if (kind == LLVMArgumentValueKind) {
			return pointer;
		}
		if (kind != LLVMInstructionValueKind) {
			return nullptr;
		}
		auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(pointer);
		if (opcode != LLVMGetElementPtr && opcode != LLVMBitCast && opcode != LLVMAddrSpaceCast) {
			return nullptr;
		}
		pointer = DynamicLLVM::LLVMGetOperand(pointer, 0);
	}
}

// The size in bytes of a type that indexes an array of textures or samplers, whose elements are pointers.
static uint64_t handleTypeSize(LLVMTypeRef type) {
	switch (DynamicLLVM::LLVMGetTypeKind(type)) {
		case LLVMPointerTypeKind:
			return 8;
		case LLVMIntegerTypeKind:
			return DynamicLLVM::LLVMGetIntTypeWidth(type) / 8;
		case LLVMArrayTypeKind:
			return DynamicLLVM::LLVMGetArrayLength(type) * handleTypeSize(DynamicLLVM::LLVMGetElementType(type));
		case LLVMStructTypeKind: {
			uint64_t size = 0;
			for (unsigned i = 0; i < DynamicLLVM::LLVMCountStructElementTypes(type); ++i) {
				size += handleTypeSize(DynamicLLVM::LLVMStructGetTypeAtIndex(type, i));
			}
			return size;
		}
		default:
			throw ImpossibleResultID("an array of textures or samplers is indexed as an array of another type");
	}
}

// Which element of an array of textures or samplers, the argument it leads back to, `pointer` points at: the index as a
// constant, and as a value when it is only known at run time. The index is kept inside the array's `length` elements.
static Iridium::SPIRV::ResultID arrayElementIndex(Iridium::SPIRV::Builder& builder, LLVMValueRef pointer, uint32_t length, std::optional<uint32_t>& constantIndex) {
	using namespace Iridium::SPIRV;
	constexpr int64_t handleSize = 8;
	auto u32Type = builder.declareType(Type(Type::IntegerTag {}, 32, false));
	int64_t constantBytes = 0;
	ResultID sum = ResultIDInvalid;
	auto step = [&](LLVMValueRef index, uint64_t stride) {
		if (DynamicLLVM::LLVMIsAConstantInt(index)) {
			constantBytes += DynamicLLVM::LLVMConstIntGetSExtValue(index) * static_cast<int64_t>(stride);
			return;
		}
		auto width = DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(index)) == LLVMIntegerTypeKind ? DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(index)) : 0;
		if ((width != 32 && width != 64) || stride == 0 || stride % handleSize != 0) {
			throw ImpossibleResultID("an array of textures or samplers is indexed in steps other than its elements");
		}
		auto value = llvmValueToResultID(builder, index);
		if (width == 64) {
			value = builder.encodeUConvert(u32Type, value);
		}
		if (stride != handleSize) {
			value = builder.encodeArithBinop(Opcode::IMul, u32Type, value, builder.declareConstantScalar<uint32_t>(stride / handleSize));
		}
		sum = sum == ResultIDInvalid ? value : builder.encodeArithBinop(Opcode::IAdd, u32Type, sum, value);
	};
	for (; DynamicLLVM::LLVMGetValueKind(pointer) != LLVMArgumentValueKind; pointer = DynamicLLVM::LLVMGetOperand(pointer, 0)) {
		if (DynamicLLVM::LLVMGetInstructionOpcode(pointer) != LLVMGetElementPtr) {
			continue;
		}
		auto type = DynamicLLVM::LLVMGetGEPSourceElementType(pointer);
		step(DynamicLLVM::LLVMGetOperand(pointer, 1), handleTypeSize(type));
		for (unsigned i = 2; i < static_cast<unsigned>(DynamicLLVM::LLVMGetNumOperands(pointer)); ++i) {
			auto index = DynamicLLVM::LLVMGetOperand(pointer, i);
			auto kind = DynamicLLVM::LLVMGetTypeKind(type);
			if (kind == LLVMArrayTypeKind) {
				type = DynamicLLVM::LLVMGetElementType(type);
				step(index, handleTypeSize(type));
			} else if (kind == LLVMStructTypeKind && DynamicLLVM::LLVMIsAConstantInt(index)) {
				auto member = DynamicLLVM::LLVMConstIntGetZExtValue(index);
				for (unsigned before = 0; before < member; ++before) {
					constantBytes += handleTypeSize(DynamicLLVM::LLVMStructGetTypeAtIndex(type, before));
				}
				type = DynamicLLVM::LLVMStructGetTypeAtIndex(type, member);
			} else {
				throw ImpossibleResultID("an array of textures or samplers is indexed as an array of another type");
			}
		}
	}
	if (constantBytes % handleSize != 0) {
		throw ImpossibleResultID("an array of textures or samplers is indexed in steps other than its elements");
	}
	const auto constantElements = constantBytes / handleSize;
	if (sum == ResultIDInvalid) {
		constantIndex = static_cast<uint32_t>(std::clamp<int64_t>(constantElements, 0, length - 1));
		return builder.declareConstantScalar<uint32_t>(*constantIndex);
	}
	if (constantElements != 0) {
		sum = builder.encodeArithBinop(Opcode::IAdd, u32Type, sum, builder.declareConstantScalar<uint32_t>(static_cast<uint32_t>(constantElements)));
	}
	return builder.encodeGLSLOp(GLSLOpcode::UMin, u32Type, { sum, builder.declareConstantScalar<uint32_t>(length - 1) });
}

// Follow resource loads, aliases and helper arguments to choose the image format at its declaration.
static bool textureUsedAtomically(LLVMValueRef texture) {
	std::unordered_set<LLVMValueRef> visited;
	std::vector<LLVMValueRef> pending { texture };
	while (!pending.empty()) {
		auto value = pending.back();
		pending.pop_back();
		if (!visited.insert(value).second) continue;
		for (auto use = DynamicLLVM::LLVMGetFirstUse(value); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind) continue;
			switch (DynamicLLVM::LLVMGetInstructionOpcode(user)) {
				case LLVMCall: {
					auto callee = DynamicLLVM::LLVMGetCalledValue(user);
					if (!callee) break;
					size_t length = 0;
					auto rawName = DynamicLLVM::LLVMGetValueName2(callee, &length);
					auto name = rawName ? std::string_view(rawName, length) : std::string_view();
					unsigned arguments = DynamicLLVM::LLVMGetNumOperands(user) - 1;
					if (arguments && DynamicLLVM::LLVMGetOperand(user, 0) == value
						&& name.substr(0, 11) == "air.atomic_" && name.find("_explicit_texture_") != name.npos) {
						return true;
					}
					if (DynamicLLVM::LLVMGetValueKind(callee) == LLVMFunctionValueKind && DynamicLLVM::LLVMGetFirstBasicBlock(callee)) {
						auto count = std::min(arguments, DynamicLLVM::LLVMCountParams(callee));
						for (unsigned i = 0; i < count; ++i) {
							if (DynamicLLVM::LLVMGetOperand(user, i) == value) pending.push_back(DynamicLLVM::LLVMGetParam(callee, i));
						}
					}
					break;
				}
				case LLVMGetElementPtr:
				case LLVMLoad:
				case LLVMBitCast:
				case LLVMAddrSpaceCast:
				case LLVMExtractValue:
				case LLVMSelect:
				case LLVMPHI:
					pending.push_back(user);
					break;
				default:
					break;
			}
		}
	}
	return false;
}

// The image type of a texture of the class `textureClassName` (texture2d, depth2d_array, texture_buffer, ...) with
// texels of `sampleTypeName` (float, half, int, ...), accessed as `accessType` says.
static Iridium::SPIRV::ResultID textureImageType(Iridium::SPIRV::Builder& builder, std::string_view textureClassName, std::string_view sampleTypeName, Iridium::TextureAccessType accessType, bool atomic = false) {
	using Iridium::TextureAccessType;
	bool texelBuffer = textureClassName == "texture_buffer";
	Iridium::SPIRV::ResultID fakeSampleType = Iridium::SPIRV::ResultIDInvalid;
	Iridium::SPIRV::ResultID realSampleType = Iridium::SPIRV::ResultIDInvalid;
	Iridium::SPIRV::Dim dimensionality;

	// TODO: find a better way to do this than just matching different strings
	if (sampleTypeName == "half") {
		// WORKAROUND: Vulkan doesn't support 16-bit samplers. not sure why the hell it doesn't when most every other graphics
		//             API does, but it doesn't. so, we work around this by sampling as a 32-bit float and converting to a 16-bit one.
		fakeSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::FloatTag {}, 32));
		realSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::FloatTag {}, 16));
	} else if (sampleTypeName == "float") {
		fakeSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::FloatTag {}, 32));
		realSampleType = fakeSampleType;
	} else if (sampleTypeName == "int" || sampleTypeName == "uint") {
		fakeSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::IntegerTag {}, 32, sampleTypeName == "int"));
		realSampleType = fakeSampleType;
	} else if (sampleTypeName == "long" || sampleTypeName == "ulong") {
		fakeSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::IntegerTag {}, 64, sampleTypeName == "long"));
		realSampleType = fakeSampleType;
	} else if (sampleTypeName == "short" || sampleTypeName == "ushort") {
		// Vulkan images have 32-bit integer sampled types only; 16-bit texels are converted (see convertTexel)
		fakeSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::IntegerTag {}, 32, sampleTypeName == "short"));
		realSampleType = builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::IntegerTag {}, 16, sampleTypeName == "short"));
	} else {
		throw ImpossibleResultID("unsupported texture sample type " + std::string(sampleTypeName));
	}

	// depth textures declare the same dimensions as the color ones
	bool isDepth = textureClassName.substr(0, 5) == "depth";
	std::string colorClassName(textureClassName);
	if (isDepth) {
		colorClassName.replace(0, 5, "texture");
	}

	// TODO: same here (find a better way...)
	bool isArrayed = false;
	bool isMultisampled = false;
	if (colorClassName == "texture2d") {
		dimensionality = Iridium::SPIRV::Dim::e2D;
	} else if (colorClassName == "texture2d_ms") {
		dimensionality = Iridium::SPIRV::Dim::e2D;
		isMultisampled = true;
	} else if (colorClassName == "texture2d_ms_array") {
		dimensionality = Iridium::SPIRV::Dim::e2D;
		isArrayed = true;
		isMultisampled = true;
	} else if (colorClassName == "texture2d_array") {
		dimensionality = Iridium::SPIRV::Dim::e2D;
		isArrayed = true;
	} else if (colorClassName == "texturecube") {
		if (accessType == TextureAccessType::Fetch) {
			dimensionality = Iridium::SPIRV::Dim::e2D;
			isArrayed = true;
		} else {
			dimensionality = Iridium::SPIRV::Dim::eCube;
		}
	} else if (colorClassName == "texturecube_array") {
		if (accessType == TextureAccessType::Fetch) {
			dimensionality = Iridium::SPIRV::Dim::e2D;
			isArrayed = true;
		} else {
			dimensionality = Iridium::SPIRV::Dim::eCube;
			isArrayed = true;
		}
	} else if (colorClassName == "texture1d") {
		dimensionality = Iridium::SPIRV::Dim::e1D;
	} else if (colorClassName == "texture1d_array") {
		dimensionality = Iridium::SPIRV::Dim::e1D;
		isArrayed = true;
	} else if (colorClassName == "texture3d") {
		dimensionality = Iridium::SPIRV::Dim::e3D;
	} else if (texelBuffer) {
		dimensionality = Iridium::SPIRV::Dim::eBuffer;
	} else {
		// any other class
		throw std::runtime_error(std::string("unsupported texture class ") + std::string(textureClassName));
	}

	bool isSampledImage = accessType == TextureAccessType::Sample || accessType == TextureAccessType::Fetch;
	auto format = Iridium::SPIRV::ImageFormat::Unknown;
	if (atomic) {
		bool signedType = sampleTypeName == "int" || sampleTypeName == "long";
		bool wide = sampleTypeName == "long" || sampleTypeName == "ulong";
		format = wide ? (signedType ? Iridium::SPIRV::ImageFormat::R64i : Iridium::SPIRV::ImageFormat::R64ui)
			: (signedType ? Iridium::SPIRV::ImageFormat::R32i : Iridium::SPIRV::ImageFormat::R32ui);
	}
	return builder.declareType(Iridium::SPIRV::Type(Iridium::SPIRV::Type::ImageTag {}, fakeSampleType, realSampleType, dimensionality, isDepth ? 1 : 2, isArrayed, isMultisampled, isSampledImage ? 1 : 2, format));
}

// The kind of the texture intrinsic `name`, and in `rest` what follows its operation: the texture class with the
// texel type (as in "2d_array.u.v4i16"), after "texture_" or "depth_", which `depth` tells.
static TextureIntrinsicKind textureIntrinsicKind(std::string_view name, std::string_view& rest, bool& depth) {
	if (name.substr(0, 11) == "air.atomic_") {
		auto separator = name.find("_explicit_texture_");
		if (separator != name.npos) {
			rest = name.substr(separator + std::string_view("_explicit_texture_").size());
			depth = false;
			return TextureIntrinsicKind::Write;
		}
	}
	static const struct { std::string_view prefix; TextureIntrinsicKind kind; } operations[] = {
		{ "air.sample_compare_", TextureIntrinsicKind::Sample }, { "air.sample_", TextureIntrinsicKind::Sample },
		{ "air.gather_compare_", TextureIntrinsicKind::Sample }, { "air.gather_", TextureIntrinsicKind::Sample },
		{ "air.calculate_clamped_lod_", TextureIntrinsicKind::Sample }, { "air.calculate_unclamped_lod_", TextureIntrinsicKind::Sample },
		{ "air.read_", TextureIntrinsicKind::Read }, { "air.write_", TextureIntrinsicKind::Write },
		{ "air.get_width_", TextureIntrinsicKind::Query }, { "air.get_height_", TextureIntrinsicKind::Query },
		{ "air.get_depth_", TextureIntrinsicKind::Query }, { "air.get_array_size_", TextureIntrinsicKind::Query },
		{ "air.get_num_samples_", TextureIntrinsicKind::Query }, { "air.get_num_mip_levels_", TextureIntrinsicKind::Query },
		{ "air.is_null_", TextureIntrinsicKind::Query },
	};
	for (const auto& operation: operations) {
		if (name.substr(0, operation.prefix.size()) != operation.prefix) {
			continue;
		}
		auto afterOperation = name.substr(operation.prefix.size());
		for (std::string_view classPrefix: { "texture_", "depth_" }) {
			if (afterOperation.substr(0, classPrefix.size()) == classPrefix) {
				rest = afterOperation.substr(classPrefix.size());
				depth = classPrefix == "depth_";
				return operation.kind;
			}
		}
	}
	return TextureIntrinsicKind::None;
}

// The image type through which the texture intrinsic call `call` (named `name`) accesses a texture that comes from the
// resource heap, as the member of an argument buffer, and the binding of the heap whose views have that type. The
// call's name says the class of the texture and the type of its texels, and how it accesses it; a read or a write
// says the texture's access qualifier in its last operand (1 read, 2 write, 3 read_write). A size query names no
// access: `writtenElsewhere` says whether the texture it queries is written, so a storage view.
static void heapTextureAccess(Iridium::SPIRV::Builder& builder, LLVMValueRef call, std::string_view name, bool writtenElsewhere, Iridium::SPIRV::ResultID& imageType, Iridium::ResourceHeapBinding& binding) {
	using Iridium::TextureAccessType;
	if (name.substr(0, 11) == "air.atomic_" && name.find("_explicit_texture_") != name.npos) {
		throw ImpossibleResultID("texture atomics on resource-heap argument buffer textures are not supported");
	}
	std::string_view rest;
	bool depth = false;
	auto kind = textureIntrinsicKind(name, rest, depth);
	if (kind == TextureIntrinsicKind::None) {
		throw ImpossibleResultID("a texture from an argument buffer is used by " + std::string(name) + ", which is not a texture intrinsic");
	}

	// "2d_array.u.v4i16": the class, then the sign and the type of the texels
	auto dot = rest.find('.');
	auto classPart = rest.substr(0, dot);
	std::string_view signToken;
	std::string_view typeToken;
	while (dot != rest.npos) {
		auto next = rest.find('.', dot + 1);
		auto token = rest.substr(dot + 1, next == rest.npos ? rest.npos : next - dot - 1);
		if (token == "s" || token == "u") {
			signToken = token;
		} else {
			typeToken = token;
		}
		dot = next;
	}
	if (classPart == "buffer_1d") {
		throw ImpossibleResultID("a texture_buffer from an argument buffer is not supported");
	}
	std::string className = std::string(depth ? "depth" : "texture") + std::string(classPart);

	std::string_view sampleType = "float";
	if (!typeToken.empty()) {
		auto scalar = typeToken.substr(typeToken[0] == 'v' ? typeToken.find_first_not_of("v0123456789") : 0);
		if (scalar == "f16") {
			sampleType = "half";
		} else if (scalar == "i32") {
			sampleType = signToken == "u" ? "uint" : "int";
		} else if (scalar == "i16") {
			sampleType = signToken == "u" ? "ushort" : "short";
		} else if (scalar != "f32") {
			throw ImpossibleResultID("a texture from an argument buffer is accessed with texels of type " + std::string(typeToken) + " (" + std::string(name) + ")");
		}
	}

	auto accessType = TextureAccessType::Sample;
	if (kind == TextureIntrinsicKind::Write) {
		accessType = TextureAccessType::Write;
	} else if (kind == TextureIntrinsicKind::Read) {
		// read(texture, ..., access): read_write textures are storage images, the others are read by coordinates
		auto argumentCount = DynamicLLVM::LLVMGetNumOperands(call) - 1;
		auto access = argumentCount > 0 ? DynamicLLVM::LLVMGetOperand(call, argumentCount - 1) : nullptr;
		bool readWrite = access && DynamicLLVM::LLVMIsAConstantInt(access) && DynamicLLVM::LLVMConstIntGetZExtValue(access) == 3;
		accessType = readWrite ? TextureAccessType::ReadWrite : TextureAccessType::Fetch;
	} else if (kind == TextureIntrinsicKind::Query && writtenElsewhere) {
		accessType = TextureAccessType::ReadWrite;
	}

	imageType = textureImageType(builder, className, sampleType, accessType, name.substr(0, 11) == "air.atomic_");
	binding = accessType == TextureAccessType::Sample ? Iridium::ResourceHeapBinding::SampledImages
		: accessType == TextureAccessType::Fetch ? Iridium::ResourceHeapBinding::FetchImages
		: Iridium::ResourceHeapBinding::StorageImages;
}

// The number of images a storage texture is bound as when it is written at a level only known at run time: the
// most levels a Metal texture has (a 16384-texel texture has 15).
static constexpr uint32_t storageLevelArraySize = 16;

// Translates the AIR texture intrinsics: sampling (with or without a depth comparison), gathers, reads, writes and size
// queries. Returns false when `name` is not one of them. `samplerFor` resolves a sampler operand (a constant sampler has no value of its own).
// `heapTextureFor` gives the pointer to a texture that comes from the resource heap, or to the faces of a cube texture that
// is read by coordinates, or ResultIDInvalid for one that is an argument; `isNonUniform` says whether a pointer to a texture or sampler is an element of the heap chosen by a value that
// may differ between invocations, so that what is loaded through it is decorated NonUniform. `isPixelSampler` says whether a
// pointer to a sampler is a constant sampler that takes coordinates in texels (coord::pixel), and `notePixelSampled` is told
// the pointer to each texture that is sampled through one. `writesSrgb` gives, for the pointer to a texture that is written,
// the boolean that says whether the texture bound to it stores sRGB values, or ResultIDInvalid when that cannot be known.
// `firstLevelImage` gives, for a texture bound as an image per level that is an element of an array of textures, the index of
// the image of its level 0; ResultIDInvalid for one that is no element of an array, whose images start at 0.
template<typename SamplerFor, typename IsReadSampler, typename HeapTextureFor, typename IsNonUniform, typename IsPixelSampler, typename NotePixelSampled, typename WritesSrgb, typename FirstLevelImage>
static bool translateAirTexture(Iridium::SPIRV::Builder& builder, LLVMValueRef inst, std::string_view name, Iridium::SPIRV::ResultID resultType, Iridium::FunctionType stage, SamplerFor&& samplerFor, IsReadSampler&& isReadSampler, HeapTextureFor&& heapTextureFor, IsNonUniform&& isNonUniform, IsPixelSampler&& isPixelSampler, NotePixelSampled&& notePixelSampled, WritesSrgb&& writesSrgb, FirstLevelImage&& firstLevelImage, Iridium::SPIRV::ResultID& resID) {
	using namespace Iridium::SPIRV;

	bool compare = name.substr(0, 25) == "air.sample_compare_depth_";
	bool sampleDepth = name.substr(0, 17) == "air.sample_depth_";
	bool sample = name.substr(0, 19) == "air.sample_texture_" || compare || sampleDepth;
	// a depth texture is read like a color one, with a constant in front of the coordinates
	bool readDepth = name.substr(0, 15) == "air.read_depth_";
	bool read = name.substr(0, 17) == "air.read_texture_" || readDepth;
	bool write = name.substr(0, 18) == "air.write_texture_";
	bool textureAtomic = name.substr(0, 11) == "air.atomic_" && name.find("_explicit_texture_") != name.npos;
	// the size, sample count and level count of a texture of any class that has them
	auto queryName = [&](std::string_view prefix) {
		return name.substr(0, prefix.size()) == prefix && (name.substr(prefix.size(), 8) == "texture_" || name.substr(prefix.size(), 6) == "depth_");
	};
	bool width = queryName("air.get_width_");
	bool height = queryName("air.get_height_");
	bool depthQuery = queryName("air.get_depth_");
	bool arraySize = queryName("air.get_array_size_");
	bool numSamples = queryName("air.get_num_samples_");
	bool numLevels = queryName("air.get_num_mip_levels_");
	// is_null_texture(): whether a texture is bound to the argument
	bool isNull = queryName("air.is_null_");
	bool query = width || height || depthQuery || arraySize || numSamples || numLevels || isNull;
	const bool clampedLod = queryName("air.calculate_clamped_lod_");
	const bool lodQuery = clampedLod || queryName("air.calculate_unclamped_lod_");
	// gather() of a color texture, gather() of a depth texture and gather_compare()
	bool gatherColor = name.substr(0, 19) == "air.gather_texture_";
	bool gatherDepth = name.substr(0, 17) == "air.gather_depth_";
	bool gatherCompare = name.substr(0, 25) == "air.gather_compare_depth_";
	bool gather = gatherColor || gatherDepth || gatherCompare;
	if (!sample && !read && !write && !query && !gather && !lodQuery && !textureAtomic) {
		return false;
	}

	// the last operand of a call is the callee; AIR comes from outside, so a call with fewer arguments than the
	// intrinsic takes is rejected instead of read past its end
	auto argumentCount = DynamicLLVM::LLVMGetNumOperands(inst) - 1;
	auto argument = [&](unsigned i) {
		if (i >= argumentCount) {
			throw ImpossibleResultID("texture intrinsic " + std::string(name) + " has too few arguments");
		}
		return DynamicLLVM::LLVMGetOperand(inst, i);
	};
	auto operand = [&](unsigned i) {
		return llvmValueToResultID(builder, argument(i));
	};

	// what is loaded through an element of the resource heap that differs between invocations is NonUniform
	bool nonUniformAccess = false;
	auto markNonUniform = [&](ResultID value) {
		if (nonUniformAccess) {
			builder.addDecoration(value, Decoration { DecorationType::NonUniform, {} });
		}
		return value;
	};

	// set by loadSampler: the sampler it loaded takes coordinates in texels
	bool pixelSampler = false;
	auto loadSampler = [&](LLVMValueRef value) {
		auto samplerPointer = samplerFor(value);
		pixelSampler = isPixelSampler(samplerPointer);
		auto samplerType = builder.declareType(Type(Type::SamplerTag {}));
		auto pointerType = builder.reverseLookupType(builder.lookupResultType(samplerPointer));
		if (!pointerType || pointerType->backingType != Type::BackingType::Pointer || pointerType->targetType != samplerType) {
			throw ImpossibleResultID("sampler operand is not a sampler argument");
		}
		nonUniformAccess = nonUniformAccess || isNonUniform(samplerPointer);
		return markNonUniform(builder.encodeLoad(samplerType, samplerPointer));
	};

	auto texturePointer = heapTextureFor(argument(0));
	if (texturePointer == ResultIDInvalid) {
		texturePointer = operand(0);
	}
	nonUniformAccess = isNonUniform(texturePointer);
	auto pointerType = builder.reverseLookupType(builder.lookupResultType(texturePointer));
	if (!pointerType || pointerType->backingType != Type::BackingType::Pointer) {
		throw ImpossibleResultID("texture operand is not a texture argument");
	}
	// A storage texture that is read or written at a level only known at run time is bound as an array with an image
	// per level (see storageLevelArraySize): the level picks the element.
	bool levelArray = builder.reverseLookupType(pointerType->targetType)->backingType == Type::BackingType::Array;
	if (levelArray) {
		auto arrayType = *builder.reverseLookupType(pointerType->targetType);
		if ((!write && !read && !query) || builder.reverseLookupType(arrayType.targetType)->backingType != Type::BackingType::Image) {
			throw ImpossibleResultID("texture bound per level is used by an intrinsic other than a read, a write or a size query");
		}
		pointerType = builder.reverseLookupType(builder.declareType(Type(Type::PointerTag {}, pointerType->pointerStorageClass, arrayType.targetType, 8)));
	}
	if (builder.reverseLookupType(pointerType->targetType)->backingType != Type::BackingType::Image) {
		throw ImpossibleResultID("texture operand is not a texture argument");
	}
	auto imageTypeID = pointerType->targetType;
	auto imageType = *builder.reverseLookupType(imageTypeID);
	// the image to access: for an array of levels it is chosen by the level, below
	auto image = levelArray ? ResultIDInvalid : markNonUniform(builder.encodeLoad(imageTypeID, texturePointer));
	auto levelBase = levelArray ? firstLevelImage(argument(0)) : ResultIDInvalid;
	// the image of a level of an array of levels, by a 32-bit index
	auto levelImageAt = [&](ResultID index) {
		if (levelBase != ResultIDInvalid) {
			// a level past those the texture is bound with would be a level of the next texture
			auto u32Type = builder.declareType(Type(Type::IntegerTag {}, 32, false));
			index = builder.encodeArithBinop(Opcode::IAdd, u32Type, levelBase,
				builder.encodeGLSLOp(GLSLOpcode::UMin, u32Type, { index, builder.declareConstantScalar<uint32_t>(storageLevelArraySize - 1) }));
		}
		auto elementPointerType = builder.declareType(Type(Type::PointerTag {}, pointerType->pointerStorageClass, imageTypeID, 8));
		auto elementPointer = builder.encodeAccessChain(elementPointerType, texturePointer, { index });
		builder.setResultType(elementPointer, elementPointerType);
		if (levelBase == ResultIDInvalid) {
			return builder.encodeLoad(imageTypeID, elementPointer);
		}
		// the element of the array of textures may be another one in each invocation
		builder.requireCapability(Capability::ShaderNonUniform);
		builder.requireCapability(Capability::StorageImageArrayDynamicIndexing);
		builder.requireCapability(Capability::StorageImageArrayNonUniformIndexing);
		builder.addDecoration(elementPointer, Decoration { DecorationType::NonUniform, {} });
		auto levelImage = builder.encodeLoad(imageTypeID, elementPointer);
		builder.addDecoration(levelImage, Decoration { DecorationType::NonUniform, {} });
		return levelImage;
	};
	// the same by an AIR level, which is unsigned and any width
	auto levelImage = [&](LLVMValueRef level) {
		auto levelLLVMType = DynamicLLVM::LLVMTypeOf(level);
		if (DynamicLLVM::LLVMGetTypeKind(levelLLVMType) != LLVMIntegerTypeKind) {
			throw ImpossibleResultID("texture level is not an integer");
		}
		auto levelValue = llvmValueToResultID(builder, level);
		if (DynamicLLVM::LLVMGetIntTypeWidth(levelLLVMType) != 32) {
			levelValue = builder.encodeUConvert(builder.declareType(Type(Type::IntegerTag {}, 32, false)), levelValue);
		}
		builder.requireCapability(Capability::StorageImageArrayDynamicIndexing);
		return levelImageAt(levelValue);
	};
	bool texelBuffer = imageType.imageDimensionality == Dim::eBuffer;
	unsigned dims = (imageType.imageDimensionality == Dim::e1D || texelBuffer) ? 1 : (imageType.imageDimensionality == Dim::e2D ? 2 : 3);
	bool arrayed = imageType.imageIsArrayed;
	bool storage = imageType.imageIsSampledIndication == 2;
	auto int32Type = builder.declareType(Type(Type::IntegerTag {}, 32, true));
	if (lodQuery) {
		if (stage != Iridium::FunctionType::Fragment) {
			throw ImpossibleResultID("texture LOD queries require a fragment function");
		}
		if (storage || imageType.imageIsMultisampled || texelBuffer) {
			throw ImpossibleResultID("texture LOD query requires a sampled texture with mip levels");
		}
		builder.requireCapability(Capability::ImageQuery);
		auto sampler = loadSampler(argument(1));
		if (pixelSampler) throw ImpossibleResultID("Vulkan cannot query LOD with an unnormalized sampler");
		auto sampledType = builder.declareType(Type(Type::SampledImageTag {}, imageTypeID));
		auto sampled = markNonUniform(builder.encodeSampledImage(sampledType, image, sampler));
		auto floatType = builder.declareType(Type(Type::FloatTag {}, 32));
		auto pairType = builder.declareType(Type(Type::VectorTag {}, 2, floatType));
		// The query uses the coordinate without an array layer, even for an array texture.
		auto pair = builder.encodeOp(Opcode::ImageQueryLod, pairType, { sampled, operand(2) });
		resID = builder.encodeCompositeExtract(resultType, pair, { clampedLod ? 0u : 1u });
		return true;
	}

	// Vulkan takes 32-bit texel indices. AIR can use narrower unsigned positions, faces, layers and levels.
	auto texelIndex = [&](ResultID value, ResultID componentType, unsigned vectorSize = 0) {
		auto component = builder.reverseLookupType(componentType);
		if (!component || component->backingType != Type::BackingType::Integer || component->scalarWidth > 32) {
			throw ImpossibleResultID("texel index must be an integer of at most 32 bits");
		}
		if (componentType == int32Type) {
			return value;
		}
		auto targetType = vectorSize ? builder.declareType(Type(Type::VectorTag {}, vectorSize, int32Type)) : int32Type;
		return encodeUnsignedResultOp(builder, Opcode::UConvert, targetType, { value });
	};
	auto scalarIndex = [&](unsigned index) {
		auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(argument(index)));
		return texelIndex(operand(index), type);
	};

	if (textureAtomic) {
		if (!storage || imageType.imageFormat == ImageFormat::Unknown) {
			throw ImpossibleResultID("texture atomics require an atomic storage image format for the texture operand");
		}
		constexpr std::string_view prefix = "air.atomic_";
		auto separator = name.find("_explicit_texture_");
		auto operation = name.substr(prefix.size(), separator - prefix.size());
		bool storeAtomic = operation == "store";
		bool loadAtomic = operation == "load";
		bool compareAtomic = operation == "compare_exchange_weak";
		bool fetch = operation.substr(0, 6) == "fetch_";
		if (fetch) operation.remove_prefix(6);
		bool signedOperation = name.find(".s.", separator) != name.npos;
		auto scalarType = imageType.targetType;
		auto scalarInfo = builder.reverseLookupType(scalarType);
		if (!scalarInfo || scalarInfo->backingType != Type::BackingType::Integer
			|| (scalarInfo->scalarWidth != 32 && scalarInfo->scalarWidth != 64)) {
			throw ImpossibleResultID("texture atomic requires a 32-bit or 64-bit integer format");
		}
		if (scalarInfo->scalarWidth == 64) {
			builder.requireExtension("SPV_EXT_shader_image_int64");
			builder.requireCapability(Capability::Int64ImageEXT);
			builder.requireCapability(Capability::Int64Atomics);
		}
		unsigned coordinateIndex = storeAtomic ? 2 : 1;
		auto coordinateLLVMType = DynamicLLVM::LLVMTypeOf(argument(coordinateIndex));
		bool vectorCoordinate = DynamicLLVM::LLVMGetTypeKind(coordinateLLVMType) == LLVMVectorTypeKind;
		unsigned coordinateWidth = vectorCoordinate ? DynamicLLVM::LLVMGetVectorSize(coordinateLLVMType) : 1;
		if (coordinateWidth != dims || vectorCoordinate != (dims > 1)) {
			throw ImpossibleResultID("texture atomic coordinate has the wrong dimension");
		}
		auto coordinateComponentLLVMType = vectorCoordinate ? DynamicLLVM::LLVMGetElementType(coordinateLLVMType) : coordinateLLVMType;
		auto coordinateComponentType = llvmTypeToSPIRVType(builder, coordinateComponentLLVMType);
		auto coordinate = texelIndex(operand(coordinateIndex), coordinateComponentType,
			vectorCoordinate ? DynamicLLVM::LLVMGetVectorSize(coordinateLLVMType) : 0);
		unsigned next = coordinateIndex + 1;
		ResultID layer = ResultIDInvalid;
		if (arrayed) {
			layer = scalarIndex(next++);
		}
		if (!texelBuffer && dims > 1) {
			auto offsetOperand = argument(next++);
			if (!DynamicLLVM::LLVMIsNull(offsetOperand)) {
				// Constants have an LLVM type even when the builder has no type recorded for their IDs.
				auto coordinateType = builder.declareType(Type(Type::VectorTag {}, dims, int32Type));
				auto offsetType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(offsetOperand));
				if (offsetType != coordinateType) {
					throw ImpossibleResultID("texture atomic offset must use 32-bit components matching its coordinate");
				}
				auto offset = llvmValueToResultID(builder, offsetOperand);
				coordinate = builder.encodeArithBinop(Opcode::IAdd, coordinateType, coordinate, offset);
			}
		}
		if (arrayed) {
			std::vector<ResultID> components;
			for (unsigned component = 0; component < dims; ++component) {
				components.push_back(dims == 1 ? coordinate
					: builder.encodeCompositeExtract(int32Type, coordinate, { component }));
			}
			components.push_back(layer);
			auto coordinateType = builder.declareType(Type(Type::VectorTag {}, dims + 1, int32Type));
			coordinate = builder.encodeOp(Opcode::CompositeConstruct, coordinateType, components);
		}
		auto atomicPointerType = builder.declareType(Type(Type::PointerTag {}, StorageClass::Image, scalarType,
			scalarInfo->scalarWidth / 8));
		auto pointer = builder.encodeOp(Opcode::ImageTexelPointer, atomicPointerType,
			{ texturePointer, coordinate, builder.declareConstantScalar<int32_t>(0) });
		auto scope = builder.memoryScope(1);
		auto vectorValue = [&](unsigned index) {
			auto llvmValue = argument(index);
			auto value = llvmValueToResultID(builder, llvmValue);
			auto llvmType = DynamicLLVM::LLVMTypeOf(llvmValue);
			if (DynamicLLVM::LLVMGetTypeKind(llvmType) == LLVMVectorTypeKind) {
				auto componentType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetElementType(llvmType));
				value = builder.encodeCompositeExtract(componentType, value, { 0 });
			}
			return builder.lookupResultType(value) == scalarType ? value : builder.encodeBitcast(scalarType, value);
		};
		auto orderAt = [&](unsigned index, uint32_t orderedSemantics = 0x8u) {
			auto value = argument(index);
			if (!DynamicLLVM::LLVMIsAConstantInt(value)) {
				throw ImpossibleResultID("texture atomic with a non-constant memory order");
			}
			return DynamicLLVM::LLVMConstIntGetZExtValue(value) == 0 ? 0u : builder.memorySemantics(0x800u | orderedSemantics);
		};
		auto vectorResult = [&](ResultID scalar) {
			auto resultInfo = builder.reverseLookupType(resultType);
			if (!resultInfo || resultInfo->backingType != Type::BackingType::Vector) {
				return builder.lookupResultType(scalar) == resultType ? scalar : builder.encodeBitcast(resultType, scalar);
			}
			auto result = builder.declareNullValue(resultType);
			auto component = builder.lookupResultType(scalar) == resultInfo->targetType
				? scalar : builder.encodeBitcast(resultInfo->targetType, scalar);
			return builder.encodeCompositeInsert(resultType, component, result, { 0 });
		};

		if (loadAtomic) {
			auto semantics = builder.declareConstantScalar<uint32_t>(orderAt(next, 0x2u));
			resID = vectorResult(builder.encodeOp(Opcode::AtomicLoad, scalarType, { pointer, scope, semantics }));
			return true;
		}
		if (storeAtomic) {
			auto semantics = builder.declareConstantScalar<uint32_t>(orderAt(next, 0x4u));
			builder.encodeOpWithoutResult(Opcode::AtomicStore,
				{ pointer, scope, semantics, vectorValue(1) });
			return true;
		}
		if (compareAtomic) {
			auto expectedPointer = operand(next++);
			auto expectedPointerInfo = builder.reverseLookupType(builder.lookupResultType(expectedPointer));
			if (!expectedPointerInfo || expectedPointerInfo->backingType != Type::BackingType::Pointer) {
				throw ImpossibleResultID("texture compare-exchange expected value is not a pointer");
			}
			auto expectedVectorType = expectedPointerInfo->targetType;
			auto expectedVector = builder.encodeLoad(expectedVectorType, expectedPointer);
			auto expectedInfo = builder.reverseLookupType(expectedVectorType);
			auto expected = expectedInfo->backingType == Type::BackingType::Vector
				? builder.encodeCompositeExtract(expectedInfo->targetType, expectedVector, { 0 }) : expectedVector;
			if (builder.lookupResultType(expected) != scalarType) expected = builder.encodeBitcast(scalarType, expected);
			auto desired = vectorValue(next++);
			auto success = builder.declareConstantScalar<uint32_t>(orderAt(next++));
			auto failure = builder.declareConstantScalar<uint32_t>(orderAt(next++, 0x2u));
			auto old = builder.encodeOp(Opcode::AtomicCompareExchange, scalarType,
				{ pointer, scope, success, failure, desired, expected });
			auto replacement = expectedInfo->backingType == Type::BackingType::Vector
				? builder.encodeCompositeInsert(expectedVectorType,
					builder.lookupResultType(old) == expectedInfo->targetType ? old : builder.encodeBitcast(expectedInfo->targetType, old),
					expectedVector, { 0 }) : old;
			builder.encodeStore(expectedPointer, replacement);
			resID = builder.encodeOp(Opcode::IEqual, resultType, { old, expected });
			return true;
		}

		Opcode opcode;
		if (operation == "exchange") opcode = Opcode::AtomicExchange;
		else if (operation == "add") opcode = Opcode::AtomicIAdd;
		else if (operation == "sub") opcode = Opcode::AtomicISub;
		else if (operation == "and") opcode = Opcode::AtomicAnd;
		else if (operation == "or") opcode = Opcode::AtomicOr;
		else if (operation == "xor") opcode = Opcode::AtomicXor;
		else if (operation == "min") opcode = signedOperation ? Opcode::AtomicSMin : Opcode::AtomicUMin;
		else if (operation == "max") opcode = signedOperation ? Opcode::AtomicSMax : Opcode::AtomicUMax;
		else throw ImpossibleResultID("unsupported texture atomic function " + std::string(name));
		auto value = vectorValue(next++);
		auto semantics = builder.declareConstantScalar<uint32_t>(orderAt(next));
		auto old = builder.encodeOp(opcode, scalarType, { pointer, scope, semantics, value });
		if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(inst)) != LLVMVoidTypeKind) {
			resID = vectorResult(old);
		}
		return true;
	}

	if (query) {
		builder.requireCapability(Capability::ImageQuery);
		bool cube = imageType.imageDimensionality == Dim::eCube;
		bool multisampled = imageType.imageIsMultisampled;
		// the size has a component per dimension (two for a cube) and one more for the layers
		unsigned sizeDims = cube ? 2 : dims;
		if (levelArray && numLevels) {
			// The array's elements past the texture's last level are bound to the last level again. Each level of a
			// texture is smaller than the one before in some dimension, so the levels are the elements whose size
			// differs from the one before.
			unsigned components = sizeDims + (arrayed ? 1 : 0);
			auto sizeType = components == 1 ? int32Type : builder.declareType(Type(Type::VectorTag {}, components, int32Type));
			auto boolType = builder.declareType(Type(Type::BooleanTag {}));
			auto boolsType = components == 1 ? boolType : builder.declareType(Type(Type::VectorTag {}, components, boolType));
			auto levelSize = [&](uint32_t level) {
				return builder.encodeOp(Opcode::ImageQuerySize, sizeType, { levelImageAt(builder.declareConstantScalar<uint32_t>(level)) });
			};
			ResultID count = builder.declareConstantScalar<int32_t>(1);
			auto previous = levelSize(0);
			for (uint32_t level = 1; level < storageLevelArraySize; ++level) {
				auto size = levelSize(level);
				auto differs = builder.encodeOp(Opcode::INotEqual, boolsType, { size, previous });
				if (components > 1) {
					differs = builder.encodeOp(Opcode::Any, boolType, { differs });
				}
				count = builder.encodeArithBinop(Opcode::IAdd, int32Type, count,
					builder.encodeOp(Opcode::Select, int32Type, { differs, builder.declareConstantScalar<int32_t>(1), builder.declareConstantScalar<int32_t>(0) }));
				previous = size;
			}
			resID = count;
			return true;
		}
		if (levelArray) {
			// a size of a level names the level; the number of layers is the same at every level
			image = (width || height || depthQuery) ? levelImage(argument(1)) : levelImageAt(builder.declareConstantScalar<uint32_t>(0));
		}
		if (numSamples) {
			// a texture that is not multisampled has one sample
			resID = multisampled ? builder.encodeOp(Opcode::ImageQuerySamples, resultType, { image }) : builder.declareConstantScalar<int32_t>(1);
			return true;
		}
		if (isNull) {
			// Indium binds a null descriptor (VK_EXT_robustness2 nullDescriptor) for a texture the app did not set,
			// which acts as if nothing were bound: it has no texels, so its size is zero. A bound texture is at
			// least one texel wide at level 0.
			auto widthType = sizeDims + (arrayed ? 1 : 0) == 1 ? int32Type : builder.declareType(Type(Type::VectorTag {}, sizeDims + (arrayed ? 1 : 0), int32Type));
			auto sizes = (storage || multisampled || texelBuffer)
				? builder.encodeOp(Opcode::ImageQuerySize, widthType, { image })
				: builder.encodeOp(Opcode::ImageQuerySizeLod, widthType, { image, builder.declareConstantScalar<int32_t>(0) });
			auto texels = widthType == int32Type ? sizes : builder.encodeCompositeExtract(int32Type, sizes, { 0 });
			resID = builder.encodeOp(Opcode::IEqual, resultType, { texels, builder.declareConstantScalar<int32_t>(0) });
			return true;
		}
		if (numLevels) {
			// a storage image view covers one level
			resID = (storage || multisampled || texelBuffer) ? builder.declareConstantScalar<int32_t>(1) : builder.encodeOp(Opcode::ImageQueryLevels, resultType, { image });
			return true;
		}
		unsigned component = width ? 0 : (height ? 1 : (depthQuery ? 2 : sizeDims));
		bool arrayedQueryName = name.size() >= 6 && name.substr(name.size() - 6) == "_array";
		if ((height && sizeDims < 2) || (depthQuery && imageType.imageDimensionality != Dim::e3D)
			|| (arraySize && (!arrayed || !arrayedQueryName))
			|| (!arraySize && component >= sizeDims)) {
			throw ImpossibleResultID("size query of a dimension the texture does not have");
		}
		// a one-dimensional texture without layers has a scalar size
		auto scalarSize = sizeDims + (arrayed ? 1 : 0) == 1;
		auto sizeType = scalarSize ? int32Type : builder.declareType(Type(Type::VectorTag {}, sizeDims + (arrayed ? 1 : 0), int32Type));
		// a storage image, a multisample image or a texel buffer has no levels to choose from
		auto sizes = (storage || multisampled || texelBuffer)
			? builder.encodeOp(Opcode::ImageQuerySize, sizeType, { image })
			: builder.encodeOp(Opcode::ImageQuerySizeLod, sizeType, { image, arraySize ? builder.declareConstantScalar<int32_t>(0) : scalarIndex(1) });
		resID = scalarSize ? sizes : builder.encodeCompositeExtract(resultType, sizes, { component });
		if (arraySize && imageType.imageDimensionality == Dim::e2D && name.find("_cube_array") != std::string_view::npos) {
			// a fetched cube array is viewed as a 2D array of its 6*N faces
			resID = builder.encodeArithBinop(Opcode::SDiv, resultType, resID, builder.declareConstantScalar<int32_t>(6));
		}
		return true;
	}

	// The texel comes back on its own or as the first member of a { texel, status } pair. A status of
	// zero means the access succeeded.
	auto resultTypeInst = builder.reverseLookupType(resultType);
	bool wrapped = resultTypeInst && resultTypeInst->backingType == Type::BackingType::Structure;
	auto valueTypeID = wrapped ? resultTypeInst->structureMembers.at(0).id : resultType;
	auto finish = [&](ResultID value) {
		resID = wrapped ? builder.encodeCompositeInsert(resultType, value, builder.declareNullValue(resultType), { 0 }) : value;
	};

	if (compare && arrayed) {
		throw ImpossibleResultID("depth comparison on an array texture is unsupported");
	}
	if (texelBuffer && (sample || gather)) {
		throw ImpossibleResultID("a texture buffer can only be read and written, not sampled or gathered");
	}
	bool cubeImage = imageType.imageDimensionality == Dim::eCube;
	bool cubeArrayTexelOp = (read || write) && name.find("_texture_cube_array.") != std::string_view::npos;
	bool cubeSingleTexelOp = (read || write) && name.find("_texture_cube.") != std::string_view::npos;
	bool cubeTexelOp = cubeArrayTexelOp || cubeSingleTexelOp || ((read || write) && cubeImage);
	if (read && cubeImage && !storage) {
		throw ImpossibleResultID("reading a sampled cube texture by integer coordinates is unsupported");
	}
	if (cubeTexelOp) {
		if (!cubeSingleTexelOp && !cubeArrayTexelOp) {
			throw ImpossibleResultID("cube texture requires a cube read/write intrinsic");
		}
		bool imageMatches = storage
			? (cubeImage && cubeArrayTexelOp == arrayed)
			: (imageType.imageDimensionality == Dim::e2D && arrayed && !imageType.imageIsMultisampled);
		if (!imageMatches) {
			throw ImpossibleResultID("cube texture read/write intrinsic does not match the texture type");
		}
	}
	if (gather && (dims == 1 || (dims == 3 && !cubeImage) || (cubeImage && arrayed))) {
		throw ImpossibleResultID("gather on a texture class that has no gather is unsupported");
	}

	// A read of a texture that is only read names a sampler (the result of air.get_read_sampler, which has no
	// value of its own) before the coordinates and, after them (and after the layer), an offset (not for one-dimensional textures). A texture that is also written
	// (and a write) has neither.
	bool readsWithSampler = read && argumentCount > 1 && isReadSampler(DynamicLLVM::LLVMGetOperand(inst, 1));
	// (a gather of a depth texture has a constant before the coordinates, as the comparing sample does)
	unsigned coordinatesIndex = (compare || gatherDepth || gatherCompare) ? 3 : ((sample || gather || readsWithSampler) ? 2 : 1);
	// and a read of one, which every class of depth texture takes as a vector
	// skips an extra integer argument in front of the coordinates of a depth read; Example (#bybylang): if read_depth and args[at] is Integer { at += 1 }
	if (readDepth && DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(argument(coordinatesIndex))) == LLVMIntegerTypeKind) {
		++coordinatesIndex;
	}
	// so does a sample of a depth texture that the compiler emits; a hand-written one may go without it
	bool depthSampleConstant = sampleDepth && !compare && argumentCount > 3
		&& DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(argument(2))) == LLVMIntegerTypeKind && !isLLVMBoolean(DynamicLLVM::LLVMTypeOf(argument(2)));
	if (depthSampleConstant) {
		coordinatesIndex = 3;
	}

	// an array texture (and a cube read/write) takes the layer/face as another coordinate (a float one when sampling)
	auto coordinates = operand(coordinatesIndex);
	// the coordinates without the layer, and the type of their components
	auto unlayeredCoordinates = coordinates;
	auto coordinatesLLVMType = DynamicLLVM::LLVMTypeOf(argument(coordinatesIndex));
	bool vectorCoordinates = DynamicLLVM::LLVMGetTypeKind(coordinatesLLVMType) == LLVMVectorTypeKind;
	auto coordinateComponentType = llvmTypeToSPIRVType(builder, vectorCoordinates ? DynamicLLVM::LLVMGetElementType(coordinatesLLVMType) : coordinatesLLVMType);
	if (read || write) {
		coordinates = texelIndex(coordinates, coordinateComponentType, vectorCoordinates ? DynamicLLVM::LLVMGetVectorSize(coordinatesLLVMType) : 0);
		coordinateComponentType = int32Type;
	}
	unsigned layerOperands = 0;
	if (cubeTexelOp) {
		// cube read/write passes a 2D integer face coordinate plus a face index (and an array slice for cube_array)
		if (!vectorCoordinates || DynamicLLVM::LLVMGetVectorSize(coordinatesLLVMType) != 2) {
			throw ImpossibleResultID("cube texture read/write expects 2D integer coordinates");
		}
		auto componentType = coordinateComponentType;
		auto face = scalarIndex(coordinatesIndex + 1);
		ResultID layer = face;
		layerOperands = 1;
		if (cubeArrayTexelOp) {
			auto slice = scalarIndex(coordinatesIndex + 2);
			auto six = integerConstantOfType(builder, componentType, 6);
			layer = builder.encodeArithBinop(Opcode::IAdd, componentType, builder.encodeArithBinop(Opcode::IMul, componentType, slice, six), face);
			layerOperands = 2;
		}
		std::vector<uint32_t> components {
			builder.encodeCompositeExtract(componentType, coordinates, { 0 }),
			builder.encodeCompositeExtract(componentType, coordinates, { 1 }),
			layer,
		};
		auto compositeType = builder.declareType(Type(Type::VectorTag {}, 3, componentType));
		coordinates = builder.encodeOp(Opcode::CompositeConstruct, compositeType, components);
	} else if (arrayed) {
		auto componentType = coordinateComponentType;
		std::vector<uint32_t> components;
		for (unsigned i = 0; i < dims; ++i) {
			components.push_back(dims == 1 ? coordinates : builder.encodeCompositeExtract(componentType, coordinates, { i }));
		}
		auto layer = sample || gather
			? builder.encodeOp(Opcode::ConvertSToF, componentType, { operand(coordinatesIndex + 1) })
			: scalarIndex(coordinatesIndex + 1);
		components.push_back(layer);
		auto compositeType = builder.declareType(Type(Type::VectorTag {}, dims + 1, componentType));
		coordinates = builder.encodeOp(Opcode::CompositeConstruct, compositeType, components);
		layerOperands = 1;
	}

	auto texelType = builder.declareType(Type(Type::VectorTag {}, 4, imageType.targetType));
	ResultID value;

	if (write) {
		// write(texture, coordinates, [layer,] color [, level]): only textures declared with write or
		// read_write access are storage images
		if (!storage) {
			throw ImpossibleResultID("write to a texture that is not declared writable");
		}
		// the level follows the color; a storage image view covers one level, so only level 0 is written
		// (a texture buffer has no levels: its last operand is a flag)
		auto level = argument(3 + layerOperands);
		if (levelArray) {
			image = levelImage(level);
		} else if (!texelBuffer && (!DynamicLLVM::LLVMIsAConstantInt(level) || DynamicLLVM::LLVMConstIntGetZExtValue(level) != 0)) {
			throw ImpossibleResultID("texture write to a level other than 0 is unsupported");
		}
		auto color = operand(2 + layerOperands);
		auto colorType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(argument(2 + layerOperands)));
		if (imageType.imageFormat == ImageFormat::Unknown) {
			builder.requireCapability(Capability::StorageImageWriteWithoutFormat);
		}
		auto texel = convertTexel(builder, color, colorType, texelType);
		if (!texelBuffer && builder.reverseLookupType(imageType.targetType)->backingType == Type::BackingType::FloatingPoint) {
			// Metal encodes what is written to a texture of an sRGB format. Vulkan has no such storage image: the
			// texture is written through a view in the UNORM format with the same layout, so the shader encodes.
			auto srgb = writesSrgb(argument(0), texturePointer);
			if (srgb != ResultIDInvalid) {
				auto boolsType = builder.declareType(Type(Type::VectorTag {}, 4, builder.declareType(Type(Type::BooleanTag {}))));
				auto everyChannel = builder.encodeOp(Opcode::CompositeConstruct, boolsType, { srgb, srgb, srgb, srgb });
				texel = builder.encodeOp(Opcode::Select, texelType, { everyChannel, encodeSrgb(builder, texel), texel });
			}
		}
		builder.encodeOpWithoutResult(Opcode::ImageWrite,
			builder.imageOperands(Opcode::ImageWrite, 3, { image, coordinates, texel }));
		return true;
	}

	if (gather) {
		// The operands after the coordinates (and the layer): gather() of a color texture has a flag, the offset
		// (2D textures only) and the component (0 to 3 for x to w); gather() of a depth texture the flag and the
		// offset, and gather_compare() the reference value in front of them. A trailing zero follows in each case.
		// The flag is true in every compiled kernel observed and does not change what the call does.
		unsigned next = coordinatesIndex + 1 + layerOperands;
		ResultID reference = 0;
		if (gatherCompare) {
			reference = operand(next++);
		}
		std::optional<unsigned> offsetIndex;
		if (!cubeImage) {
			offsetIndex = next + 1;
		}
		ResultID component = 0;
		if (gatherColor) {
			auto componentValue = argument(cubeImage ? next : next + 2);
			if (!DynamicLLVM::LLVMIsAConstantInt(componentValue) || DynamicLLVM::LLVMConstIntGetZExtValue(componentValue) > 3) {
				throw ImpossibleResultID("texture gather with a component that is not a constant between 0 and 3");
			}
			component = builder.declareConstantScalar<uint32_t>(static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(componentValue)));
		}
		auto sampler = loadSampler(argument(1));
		auto sampledType = builder.declareType(Type(Type::SampledImageTag {}, imageTypeID));
		auto sampled = markNonUniform(builder.encodeSampledImage(sampledType, image, sampler));

		std::vector<uint32_t> arguments { sampled, coordinates };
		if (gatherCompare) {
			arguments.push_back(reference);
		} else if (gatherColor) {
			arguments.push_back(component);
		} else {
			// the components of a depth texture are all the depth value
			arguments.push_back(builder.declareConstantScalar<uint32_t>(0));
		}
		if (offsetIndex) {
			auto offset = argument(*offsetIndex);
			if (!DynamicLLVM::LLVMIsNull(offset)) {
				bool constantOffset;
				auto offsetID = airTexelOffset(builder, offset, constantOffset);
				if (constantOffset) {
					// image operands: ConstOffset = 0x8
					arguments.push_back(0x8);
					arguments.push_back(offsetID);
				} else {
					// a gather reads the base level
					arguments[1] = offsetSampleCoordinates(builder, image, dims, arrayed, coordinates, coordinateComponentType, offset, builder.declareConstantScalar<int32_t>(0));
				}
			}
		}

		if (gatherCompare) {
			finish(builder.encodeOp(Opcode::ImageDrefGather, valueTypeID,
				builder.imageOperands(Opcode::ImageDrefGather, 3, std::move(arguments))));
			return true;
		}
		value = builder.encodeOp(Opcode::ImageGather, texelType,
			builder.imageOperands(Opcode::ImageGather, 3, std::move(arguments)));
	} else if (sample && isReadSampler(argument(1))) {
		} else if (sample) {
		auto sampler = loadSampler(argument(1));
		auto sampledType = builder.declareType(Type(Type::SampledImageTag {}, imageTypeID));
		auto sampled = markNonUniform(builder.encodeSampledImage(sampledType, image, sampler));

		// The operands that follow the coordinates (and the layer, or the depth reference) are an offset
		// (not for cube textures), a flag that selects an explicit LOD, and that LOD.
		bool cube = imageType.imageDimensionality == Dim::eCube;
		unsigned lodFlagIndex = compare ? (cube ? 5 : 7) : (cube ? 3 : 5) + layerOperands;
		if (depthSampleConstant) {
			++lodFlagIndex;
		} else if (sampleDepth && lodFlagIndex > 3 && (lodFlagIndex >= argumentCount || !DynamicLLVM::LLVMIsAConstantInt(argument(lodFlagIndex)))) {
			--lodFlagIndex;
		}
		// The calls end with the flag, the LOD, the minimum LOD and an integer, whatever operands come before them (a
		// depth texture's take one more before the coordinates); where they do, that places the flag.
		if (argumentCount >= 4) {
			auto isKind = [&](unsigned index, LLVMTypeKind kind) { return DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(argument(index))) == kind; };
			unsigned flag = argumentCount - 4;
			if (isLLVMBoolean(DynamicLLVM::LLVMTypeOf(argument(flag))) && isKind(flag + 1, LLVMFloatTypeKind) && isKind(flag + 2, LLVMFloatTypeKind)
				&& isKind(flag + 3, LLVMIntegerTypeKind) && !isLLVMBoolean(DynamicLLVM::LLVMTypeOf(argument(flag + 3)))) {
				lodFlagIndex = flag;
			}
		}
		// A sample with gradients (air.sample_*_grad) has the two gradients after the coordinates (and the layer, and
		// the reference value), then the minimum LOD, and (not for cube textures) a flag and the offset.
		bool gradientSample = name.find("_grad.") != name.npos;
		unsigned gradientIndex = coordinatesIndex + 1 + layerOperands + (compare ? 1 : 0);
		if (gradientSample && gradientIndex + (cube ? 3 : 5) > argumentCount) {
			throw ImpossibleResultID("a sample with gradients has too few operands");
		}
		auto offset = cube ? nullptr : argument(gradientSample ? gradientIndex + 4 : lodFlagIndex - 1);
		auto lodFlag = !gradientSample && lodFlagIndex < argumentCount ? argument(lodFlagIndex) : nullptr;
		bool givenLod = (lodFlag && DynamicLLVM::LLVMIsAConstantInt(lodFlag)) ? (DynamicLLVM::LLVMConstIntGetZExtValue(lodFlag) != 0) : false;
		// A sampler with coordinates in texels reads the base level, and Vulkan allows it no implicit LOD (nor does Metal any
		// other level), so its samples take level 0 explicitly.
		bool explicitLod = !gradientSample && (givenLod || stage != Iridium::FunctionType::Fragment || pixelSampler);
		if (pixelSampler) {
			notePixelSampled(texturePointer);
		}
		bool hasOffset = offset && !DynamicLLVM::LLVMIsNull(offset);
		bool constantOffset = true;
		auto offsetID = hasOffset ? airTexelOffset(builder, offset, constantOffset) : ResultIDInvalid;
		auto floatType = builder.declareType(Type(Type::FloatTag {}, 32));
		auto lod = givenLod ? operand(lodFlagIndex + 1) : builder.declareConstantScalar<float>(0);

		// Vulkan has no sampling with an offset that is only known at run time, so such an offset moves the coordinates
		// instead (see offsetSampleCoordinates), by the size of the level the LOD selects.
		bool gradients = gradientSample;
		ResultID gradientX = gradientSample ? operand(gradientIndex) : ResultIDInvalid;
		ResultID gradientY = gradientSample ? operand(gradientIndex + 1) : ResultIDInvalid;
		if (gradientSample && hasOffset && !constantOffset) {
			throw ImpossibleResultID("a sample with gradients and an offset only known at run time is unsupported");
		}
		if (hasOffset && !constantOffset) {
			ResultID level;
			if (explicitLod) {
				level = givenLod ? offsetLevel(builder, image, lod, floatType) : builder.declareConstantScalar<int32_t>(0);
			} else {
				builder.requireCapability(Capability::ImageQuery);
				auto lodPair = builder.encodeOp(Opcode::ImageQueryLod, builder.declareType(Type(Type::VectorTag {}, 2, floatType)), { sampled, unlayeredCoordinates });
				level = offsetLevel(builder, image, builder.encodeCompositeExtract(floatType, lodPair, { 0 }), floatType);
				// The implicit LOD would follow the moved coordinates, which differ from the passed ones where the
				// offset differs between neighbouring fragments; take it from the passed coordinates instead.
				auto unlayeredType = llvmTypeToSPIRVType(builder, coordinatesLLVMType);
				gradientX = builder.encodeOp(Opcode::DPdx, unlayeredType, { unlayeredCoordinates });
				gradientY = builder.encodeOp(Opcode::DPdy, unlayeredType, { unlayeredCoordinates });
				gradients = true;
			}
			coordinates = offsetSampleCoordinates(builder, image, dims, arrayed, coordinates, coordinateComponentType, offset, level);
		}
		bool constOffsetOperand = hasOffset && constantOffset;

		std::vector<uint32_t> arguments { sampled, coordinates };
		if (compare) {
			// the reference value follows the coordinates and the layer
			arguments.push_back(operand(coordinatesIndex + 1 + layerOperands));
		}
		// image operands: Lod = 0x2, Grad = 0x4, ConstOffset = 0x8
		uint32_t imageOperands = (gradients ? 0x4 : (explicitLod ? 0x2 : 0)) | (constOffsetOperand ? 0x8 : 0);
		if (imageOperands) {
			arguments.push_back(imageOperands);
			if (gradients) {
				arguments.push_back(gradientX);
				arguments.push_back(gradientY);
			} else if (explicitLod) {
				arguments.push_back(lod);
			}
			if (constOffsetOperand) {
				arguments.push_back(offsetID);
			}
		}

		bool explicitSample = explicitLod || gradients;
		if (compare) {
			auto opcode = explicitSample ? Opcode::ImageSampleDrefExplicitLod : Opcode::ImageSampleDrefImplicitLod;
			finish(builder.encodeOp(opcode, valueTypeID, builder.imageOperands(opcode, 3, std::move(arguments))));
			return true;
		}
		const auto opcode = explicitSample ? Opcode::ImageSampleExplicitLod : Opcode::ImageSampleImplicitLod;
		value = builder.encodeOp(opcode, texelType, builder.imageOperands(opcode, 2, std::move(arguments)));
		if (sampleDepth) {
			finish(builder.encodeCompositeExtract(valueTypeID, value, { 0 }));
			return true;
		}
	} else if (imageType.imageIsMultisampled) {
		// read(coordinates, [layer,] sample): a fetch of one sample, which has no level
		if (!read || storage) {
			throw ImpossibleResultID("multisample textures can only be read, with a sample index");
		}
		if (arrayed) {
			builder.requireCapability(Capability::ImageMSArray);
		}
		// image operands: Sample = 0x40
		value = builder.encodeOp(Opcode::ImageFetch, texelType, builder.imageOperands(Opcode::ImageFetch, 2,
			{ image, coordinates, 0x40, scalarIndex(coordinatesIndex + 1 + layerOperands) }));
	} else {
		std::vector<uint32_t> arguments { image, coordinates };
		if (!storage && !texelBuffer) {
			// a sampled image is read with OpImageFetch, which takes the level
			// (a one-dimensional texture or cube texture has no offset)
			bool hasOffsetOperand = readsWithSampler && dims > 1 && !cubeTexelOp;
			unsigned levelIndex = coordinatesIndex + layerOperands + (hasOffsetOperand ? 2 : 1);
			auto offset = hasOffsetOperand ? argument(levelIndex - 1) : nullptr;
			bool hasOffset = offset && !DynamicLLVM::LLVMIsNull(offset);
			bool constantOffset = true;
			auto offsetID = hasOffset ? airTexelOffset(builder, offset, constantOffset) : ResultIDInvalid;
			if (hasOffset && !constantOffset) {
				throw ImpossibleResultID("texture read with a non-constant offset");
			}
			bool constOffsetOperand = hasOffset && constantOffset;
			// image operands: Lod = 0x2, ConstOffset = 0x8
			arguments.push_back(0x2 | (constOffsetOperand ? 0x8 : 0));
			arguments.push_back(scalarIndex(levelIndex));
			if (constOffsetOperand) {
				arguments.push_back(offsetID);
			}
		}
		if (storage) {
			if (imageType.imageFormat == ImageFormat::Unknown) {
				builder.requireCapability(Capability::StorageImageReadWithoutFormat);
			}
			if (levelArray) {
				// read(texture, coordinates, [layer,] level)
				arguments[0] = levelImage(argument(coordinatesIndex + layerOperands + 1));
			}
		}
		const auto opcode = storage ? Opcode::ImageRead : Opcode::ImageFetch;
		value = builder.encodeOp(opcode, texelType, builder.imageOperands(opcode, 2, std::move(arguments)));
	}

	// a depth texture yields a single value, the first component of the fetched texel
	if (readDepth) {
		value = builder.encodeCompositeExtract(imageType.targetType, value, { 0 });
		texelType = imageType.targetType;
	}
	finish(convertTexel(builder, value, texelType, valueTypeID));
	return true;
}

static Iridium::StructMemberInfo::Access airArgumentAccess(const std::vector<LLVMValueRef>& operands) {
	using Access = Iridium::StructMemberInfo::Access;
	for (auto operand: operands) {
		if (!operand || !DynamicLLVM::LLVMIsAMDString(operand)) {
			continue;
		}
		auto value = llvmMDStringToStringView(operand);
		if (value == "air.read_write") return Access::ReadWrite;
		if (value == "air.write") return Access::WriteOnly;
	}
	return Access::ReadOnly;
}

static std::optional<std::pair<std::string, size_t>> airArrayType(std::string_view name) {
	constexpr std::string_view prefix = "array<";
	if (name.size() <= prefix.size() || name.substr(0, prefix.size()) != prefix || name.back() != '>') {
		return std::nullopt;
	}
	size_t comma = std::string_view::npos;
	unsigned depth = 0;
	for (size_t i = prefix.size(); i + 1 < name.size(); ++i) {
		if (name[i] == '<') ++depth;
		else if (name[i] == '>') {
			if (depth == 0) return std::nullopt;
			--depth;
		}
		else if (name[i] == ',' && depth == 0) comma = i;
	}
	if (comma == std::string_view::npos || depth != 0 || comma == prefix.size()) {
		return std::nullopt;
	}
	auto first = name.find_first_not_of(" \t", comma + 1);
	auto last = name.find_last_not_of(" \t", name.size() - 2);
	if (first == std::string_view::npos || last < first) {
		return std::nullopt;
	}
	size_t length = 0;
	for (size_t i = first; i <= last; ++i) {
		if (name[i] < '0' || name[i] > '9' || length > (std::numeric_limits<size_t>::max() - 9) / 10) {
			return std::nullopt;
		}
		length = length * 10 + static_cast<size_t>(name[i] - '0');
	}
	auto elementEnd = name.find_last_not_of(" \t", comma - 1);
	if (elementEnd < prefix.size()) return std::nullopt;
	return std::pair<std::string, size_t> { std::string(name.substr(prefix.size(), elementEnd + 1 - prefix.size())), length };
}

static Iridium::StructMemberInfo airValueType(std::string typeName, size_t size, size_t alignment,
	LLVMValueRef structNode = nullptr, unsigned depth = 0) {
	using Info = Iridium::StructMemberInfo;
	Iridium::TranslationBudget::Nesting nesting("AIR reflection type");
	Iridium::TranslationBudget::currentBytes(sizeof(Info) + typeName.size(), "AIR reflection type");
	Info result;
	result.typeName = std::move(typeName);
	result.size = size;
	result.alignment = alignment;
	if (depth == 64) {
		// An opaque member can still be reflected without rejecting the shader.
		return result;
	}
	if (auto array = airArrayType(result.typeName)) {
		result.kind = Info::Kind::Array;
		result.arrayLength = array->second;
		result.stride = result.arrayLength == 0 ? 0 : size / result.arrayLength;
		result.children.push_back(airValueType(array->first, result.stride, alignment, structNode, depth + 1));
	} else if (result.typeName == "sampler") {
		result.kind = Info::Kind::Sampler;
	} else if (result.typeName.find("texture") != std::string::npos || result.typeName.compare(0, 5, "depth") == 0) {
		result.kind = Info::Kind::Texture;
	} else if (structNode) {
		result.kind = Info::Kind::Struct;
		result.children = airStructMembers(structNode, depth + 1);
	}
	return result;
}

static Iridium::StructMemberInfo airDescriptorType(LLVMValueRef descriptor, std::string typeName,
	size_t outerSize, LLVMValueRef inheritedStruct, unsigned depth) {
	using Info = Iridium::StructMemberInfo;
	auto operands = airParameterOperands(descriptor);
	auto integer = [](LLVMValueRef value) -> size_t {
		return value && DynamicLLVM::LLVMIsAConstantInt(value) ? DynamicLLVM::LLVMConstIntGetZExtValue(value) : 0;
	};
	auto stringValue = [](LLVMValueRef value) {
		return value && DynamicLLVM::LLVMIsAMDString(value) ? std::string(llvmMDStringToStringView(value)) : std::string();
	};

	size_t dataSize = outerSize;
	size_t alignment = 0;
	size_t argumentIndex = 0;
	size_t argumentCount = 1;
	LLVMValueRef structNode = inheritedStruct;
	for (size_t i = 0; i < operands.size(); ++i) {
		if (!operands[i] || !DynamicLLVM::LLVMIsAMDString(operands[i])) continue;
		auto key = llvmMDStringToStringView(operands[i]);
		if (i + 1 < operands.size() && key == "air.arg_type_name") typeName = stringValue(operands[i + 1]);
		else if (i + 1 < operands.size() && key == "air.arg_type_size") dataSize = integer(operands[i + 1]);
		else if (i + 1 < operands.size() && key == "air.arg_type_align_size") alignment = integer(operands[i + 1]);
		else if (i + 1 < operands.size() && key == "air.struct_type_info"
			&& operands[i + 1] && DynamicLLVM::LLVMIsAMDNode(operands[i + 1])) structNode = operands[i + 1];
		else if (i + 1 < operands.size() && key == "air.location_index") {
			argumentIndex = integer(operands[i + 1]);
			if (i + 2 < operands.size() && operands[i + 2] && DynamicLLVM::LLVMIsAConstantInt(operands[i + 2])) {
				argumentCount = integer(operands[i + 2]);
			}
		}
	}

	auto kind = operands.size() > 1 && operands[1] && DynamicLLVM::LLVMIsAMDString(operands[1])
		? llvmMDStringToStringView(operands[1]) : std::string_view();
	Info result;
	if (kind == "air.buffer" || kind == "air.indirect_buffer") {
		result.kind = Info::Kind::Pointer;
		result.typeName = typeName;
		result.size = dataSize;
		result.alignment = alignment;
		result.argumentIndex = argumentIndex;
		result.access = airArgumentAccess(operands);
		result.argumentBuffer = kind == "air.indirect_buffer";
		result.children.push_back(airValueType(typeName, dataSize, alignment, structNode, depth));
		return result;
	}

	result = airValueType(typeName, dataSize, alignment, structNode, depth);
	result.argumentIndex = argumentIndex;
	result.access = airArgumentAccess(operands);
	if ((kind == "air.texture" || kind == "air.sampler") && argumentCount > 1
		&& result.kind != Info::Kind::Array) {
		Info element = result;
		element.arrayLength = 1;
		element.stride = 0;
		result = Info {};
		result.kind = Info::Kind::Array;
		result.typeName = typeName;
		result.size = outerSize;
		result.alignment = alignment;
		result.arrayLength = argumentCount;
		result.stride = argumentCount == 0 ? 0 : outerSize / argumentCount;
		result.argumentIndex = argumentIndex;
		result.argumentIndexStride = 1;
		result.children.push_back(std::move(element));
	} else if ((kind == "air.texture" || kind == "air.sampler")
		&& result.kind == Info::Kind::Array) {
		result.argumentIndexStride = 1;
		result.children.front().access = result.access;
	}
	return result;
}

// The recursive members described by an air.struct_type_info node. AIR gives every direct member's
// byte range and follows opaque members with the descriptor that supplies their element type.
static std::vector<Iridium::StructMemberInfo> airStructMembers(LLVMValueRef node, unsigned depth) {
	const size_t count = DynamicLLVM::LLVMGetMDNodeNumOperands(node);
	Iridium::TranslationBudget::currentBytes(count * sizeof(LLVMValueRef), "AIR structure metadata");
	std::vector<LLVMValueRef> operands(count);
	DynamicLLVM::LLVMGetMDNodeOperands(node, operands.data());

	std::vector<Iridium::StructMemberInfo> members;
	LLVMValueRef nestedStruct = nullptr;
	for (size_t i = 0; i < operands.size();) {
		if (operands[i] && DynamicLLVM::LLVMIsAMDString(operands[i])) {
			if (llvmMDStringToStringView(operands[i]) == "air.struct_type_info" && i + 1 < operands.size()
				&& operands[i + 1] && DynamicLLVM::LLVMIsAMDNode(operands[i + 1])) {
				nestedStruct = operands[i + 1];
			}
			i += 2;
			continue;
		}
		if (i + 4 >= operands.size() || !operands[i] || !DynamicLLVM::LLVMIsAConstantInt(operands[i])
			|| !operands[i + 1] || !DynamicLLVM::LLVMIsAConstantInt(operands[i + 1])
			|| !operands[i + 3] || !DynamicLLVM::LLVMIsAMDString(operands[i + 3])
			|| !operands[i + 4] || !DynamicLLVM::LLVMIsAMDString(operands[i + 4])) {
			// reflection only describes the shader, so stop at anything unrecognized rather than fail
			break;
		}
		const size_t offset = DynamicLLVM::LLVMConstIntGetZExtValue(operands[i]);
		const size_t size = DynamicLLVM::LLVMConstIntGetZExtValue(operands[i + 1]);
		const std::string typeName(llvmMDStringToStringView(operands[i + 3]));
		const std::string name(llvmMDStringToStringView(operands[i + 4]));
		LLVMValueRef descriptor = nullptr;
		size_t argumentIndex = 0;
		i += 5;
		if (i + 1 < operands.size() && operands[i] && DynamicLLVM::LLVMIsAMDString(operands[i])
			&& llvmMDStringToStringView(operands[i]) == "air.indirect_argument") {
			if (operands[i + 1] && DynamicLLVM::LLVMIsAMDNode(operands[i + 1])) {
				descriptor = operands[i + 1];
			} else if (operands[i + 1] && DynamicLLVM::LLVMIsAConstantInt(operands[i + 1])) {
				argumentIndex = DynamicLLVM::LLVMConstIntGetZExtValue(operands[i + 1]);
			}
			i += 2;
		}
		auto member = descriptor ? airDescriptorType(descriptor, typeName, size, nestedStruct, depth)
			: airValueType(typeName, size, 0, nestedStruct, depth);
		if (!descriptor) member.argumentIndex = argumentIndex;
		member.offset = offset;
		member.name = name;
		members.push_back(std::move(member));
		nestedStruct = nullptr;
	}
	return members;
}

namespace {

size_t metadataInteger(LLVMValueRef value) {
	return value && DynamicLLVM::LLVMIsAConstantInt(value)
		? static_cast<size_t>(DynamicLLVM::LLVMConstIntGetZExtValue(value)) : 0;
}

std::string metadataString(LLVMValueRef value) {
	return value && DynamicLLVM::LLVMIsAMDString(value)
		? std::string(llvmMDStringToStringView(value)) : std::string();
}

LLVMValueRef metadataValue(const std::vector<LLVMValueRef>& fields, std::string_view key) {
	for (size_t i = 0; i + 1 < fields.size(); ++i) {
		if (fields[i] && DynamicLLVM::LLVMIsAMDString(fields[i])
			&& llvmMDStringToStringView(fields[i]) == key) {
			return fields[i + 1];
		}
	}
	return nullptr;
}

std::vector<LLVMValueRef> metadataFields(LLVMValueRef node) {
	std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(node));
	DynamicLLVM::LLVMGetMDNodeOperands(node, fields.data());
	return fields;
}

std::shared_ptr<Iridium::ArgumentBufferInfo> airArgumentBufferLayout(LLVMValueRef descriptor,
	unsigned depth, std::set<LLVMValueRef>& active);

std::vector<Iridium::ArgumentBufferMemberInfo> airArgumentBufferMembers(LLVMValueRef node,
	unsigned depth, std::set<LLVMValueRef>& active, const std::string& prefix = {}, size_t baseOffset = 0) {
	if (depth > 16) {
		throw ImpossibleResultID("argument-buffer metadata is more than 16 levels deep");
	}
	if (!active.insert(node).second) {
		throw ImpossibleResultID("argument-buffer metadata contains a cycle");
	}
	struct RemoveActive {
		std::set<LLVMValueRef>& active;
		LLVMValueRef node;
		~RemoveActive() { active.erase(node); }
	} remove { active, node };

	auto fields = metadataFields(node);
	std::vector<Iridium::ArgumentBufferMemberInfo> members;
	LLVMValueRef nestedByValue = nullptr;
	for (size_t i = 0; i < fields.size();) {
		if (fields[i] && DynamicLLVM::LLVMIsAMDString(fields[i])) {
			if (llvmMDStringToStringView(fields[i]) == "air.struct_type_info"
				&& i + 1 < fields.size() && fields[i + 1] && DynamicLLVM::LLVMIsAMDNode(fields[i + 1])) {
				nestedByValue = fields[i + 1];
			}
			i += 2;
			continue;
		}
		if (i + 4 >= fields.size() || !DynamicLLVM::LLVMIsAConstantInt(fields[i])
			|| !DynamicLLVM::LLVMIsAConstantInt(fields[i + 1])
			|| !DynamicLLVM::LLVMIsAMDString(fields[i + 3]) || !DynamicLLVM::LLVMIsAMDString(fields[i + 4])) {
			throw ImpossibleResultID("malformed air.struct_type_info argument-buffer member");
		}
		const size_t offset = metadataInteger(fields[i]);
		const size_t size = metadataInteger(fields[i + 1]);
		const std::string typeName = metadataString(fields[i + 3]);
		const std::string name = metadataString(fields[i + 4]);
		i += 5;
		LLVMValueRef indirect = nullptr;
		if (i < fields.size() && fields[i] && DynamicLLVM::LLVMIsAMDString(fields[i])
			&& llvmMDStringToStringView(fields[i]) == "air.indirect_argument") {
			++i;
			if (i < fields.size()) {
				if (fields[i] && DynamicLLVM::LLVMIsAMDNode(fields[i])) {
					indirect = fields[i];
				}
				++i;
			}
		}

		if (nestedByValue) {
			auto nested = airArgumentBufferMembers(nestedByValue, depth + 1, active,
				prefix + name + ".", baseOffset + offset);
			members.insert(members.end(), std::make_move_iterator(nested.begin()),
				std::make_move_iterator(nested.end()));
			nestedByValue = nullptr;
			continue;
		}
		if (!indirect) {
			throw ImpossibleResultID("air.indirect_argument has no descriptor");
		}

		auto description = metadataFields(indirect);
		if (description.size() < 2 || !DynamicLLVM::LLVMIsAMDString(description[1])) {
			throw ImpossibleResultID("malformed air.indirect_argument descriptor");
		}
		const std::string kind = metadataString(description[1]);
		Iridium::ArgumentBufferMemberInfo member;
		member.name = prefix + name;
		member.offset = baseOffset + offset;
		member.byteSize = size;
		member.id = metadataInteger(metadataValue(description, "air.location_index"));
		for (size_t field = 2; field + 2 < description.size(); ++field) {
			if (description[field] && DynamicLLVM::LLVMIsAMDString(description[field])
				&& llvmMDStringToStringView(description[field]) == "air.location_index"
				&& DynamicLLVM::LLVMIsAConstantInt(description[field + 2])) {
				member.arrayLength = metadataInteger(description[field + 2]);
				break;
			}
		}
		if (member.arrayLength == 0 || size % member.arrayLength != 0) {
			throw ImpossibleResultID("argument-buffer member size does not match its array length");
		}
		member.byteSize /= member.arrayLength;

		if (kind == "air.texture") {
			member.kind = Iridium::ArgumentBufferMemberKind::Texture;
			if (std::find_if(description.begin(), description.end(), [](LLVMValueRef value) {
				return value && DynamicLLVM::LLVMIsAMDString(value)
					&& llvmMDStringToStringView(value) == "air.write";
			}) != description.end()) {
				member.textureAccessType = Iridium::TextureAccessType::Write;
			} else if (std::find_if(description.begin(), description.end(), [](LLVMValueRef value) {
				return value && DynamicLLVM::LLVMIsAMDString(value)
					&& llvmMDStringToStringView(value) == "air.read_write";
			}) != description.end()) {
				member.textureAccessType = Iridium::TextureAccessType::ReadWrite;
			} else if (std::find_if(description.begin(), description.end(), [](LLVMValueRef value) {
				return value && DynamicLLVM::LLVMIsAMDString(value)
					&& llvmMDStringToStringView(value) == "air.read";
			}) != description.end()) {
				// A read-only texture uses the sampled-image heap and is fetched by coordinates.
				member.textureAccessType = Iridium::TextureAccessType::Fetch;
			}
		} else if (kind == "air.sampler") {
			member.kind = Iridium::ArgumentBufferMemberKind::Sampler;
		} else if (kind == "air.buffer" || kind == "air.indirect_buffer") {
			member.kind = Iridium::ArgumentBufferMemberKind::Pointer;
			member.writable = std::any_of(description.begin(), description.end(), [](LLVMValueRef value) {
				return value && DynamicLLVM::LLVMIsAMDString(value)
					&& llvmMDStringToStringView(value) == "air.read_write";
			});
			if (kind == "air.indirect_buffer") {
				member.nestedArgumentBuffer = airArgumentBufferLayout(indirect, depth + 1, active);
			}
		} else if (kind == "air.indirect_constant") {
			member.kind = Iridium::ArgumentBufferMemberKind::Data;
		} else {
			throw ImpossibleResultID("unsupported argument-buffer member kind " + kind + " (" + typeName + ")");
		}
		members.push_back(std::move(member));
	}
	return members;
}

std::shared_ptr<Iridium::ArgumentBufferInfo> airArgumentBufferLayout(LLVMValueRef descriptor,
	unsigned depth, std::set<LLVMValueRef>& active) {
	auto fields = metadataFields(descriptor);
	auto structInfo = metadataValue(fields, "air.struct_type_info");
	if (!structInfo || !DynamicLLVM::LLVMIsAMDNode(structInfo)) {
		throw ImpossibleResultID("air.indirect_buffer has no air.struct_type_info");
	}
	auto result = std::make_shared<Iridium::ArgumentBufferInfo>();
	result->index = metadataInteger(metadataValue(fields, "air.location_index"));
	result->name = metadataString(metadataValue(fields, "air.arg_name"));
	result->encodedLength = metadataInteger(metadataValue(fields, "air.arg_type_size"));
	result->alignment = metadataInteger(metadataValue(fields, "air.arg_type_align_size"));
	if (result->alignment == 0) {
		result->alignment = 8;
	}
	result->members = airArgumentBufferMembers(structInfo, depth, active);
	return result;
}

std::optional<Iridium::ArgumentBufferInfo> airArgumentBufferInfo(LLVMValueRef descriptor) {
	auto fields = metadataFields(descriptor);
	if (fields.size() < 2 || metadataString(fields[1]) != "air.indirect_buffer") {
		return std::nullopt;
	}
	// The layout only serves argument encoders made from the function, which can run without it: a member this does not
	// know (a function table, a command buffer) must not keep the function from being translated.
	try {
		std::set<LLVMValueRef> active;
		return *airArgumentBufferLayout(descriptor, 0, active);
	} catch (const ImpossibleResultID&) {
		return std::nullopt;
	}
}

}

static std::vector<Iridium::FunctionInfo::TileAttachmentInfo> airTileAttachments(LLVMValueRef descriptor) {
	auto node = findAIMDValue(descriptor, "air.struct_type_info");
	if (!node || DynamicLLVM::LLVMIsAMDString(node)) {
		throw ImpossibleResultID("implicit imageblock has no struct metadata");
	}
	std::vector<LLVMValueRef> operands(DynamicLLVM::LLVMGetMDNodeNumOperands(node));
	DynamicLLVM::LLVMGetMDNodeOperands(node, operands.data());
	std::vector<Iridium::FunctionInfo::TileAttachmentInfo> attachments;
	for (size_t i = 0; i < operands.size();) {
		if (i + 4 >= operands.size() || !DynamicLLVM::LLVMIsAConstantInt(operands[i])
			|| !DynamicLLVM::LLVMIsAConstantInt(operands[i + 1])
			|| !DynamicLLVM::LLVMIsAMDString(operands[i + 3]) || !DynamicLLVM::LLVMIsAMDString(operands[i + 4])) {
			throw ImpossibleResultID("implicit imageblock has malformed struct metadata");
		}
		Iridium::FunctionInfo::TileAttachmentInfo attachment;
		attachment.offset = DynamicLLVM::LLVMConstIntGetZExtValue(operands[i]);
		attachment.size = DynamicLLVM::LLVMConstIntGetZExtValue(operands[i + 1]);
		attachment.typeName = std::string(llvmMDStringToStringView(operands[i + 3]));
		attachment.name = std::string(llvmMDStringToStringView(operands[i + 4]));
		i += 5;
		bool found = false;
		while (i < operands.size() && DynamicLLVM::LLVMIsAMDString(operands[i])) {
			auto key = llvmMDStringToStringView(operands[i++]);
			if (i >= operands.size()) throw ImpossibleResultID("implicit imageblock metadata key has no value");
			if (key == "air.render_target" && DynamicLLVM::LLVMIsAConstantInt(operands[i])) {
				attachment.attachment = DynamicLLVM::LLVMConstIntGetZExtValue(operands[i]);
				found = true;
			}
			++i;
		}
		if (!found || attachment.attachment >= 8 || !attachment.size) {
			throw ImpossibleResultID("implicit imageblock member has no valid air.render_target");
		}
		attachments.push_back(std::move(attachment));
	}
	return attachments;
}

// The packed state of a constant sampler, from the initializer of its global variable. The state is one 64-bit
// integer, or the first of the integers of an array (the compiler also emits a second word, which holds no
// sampler state this translation uses).
static uint64_t airSamplerStateWord(LLVMValueRef initializer) {
	if (initializer && DynamicLLVM::LLVMIsAConstantInt(initializer)) {
		return DynamicLLVM::LLVMConstIntGetZExtValue(initializer);
	}
	if (initializer && DynamicLLVM::LLVMGetValueKind(initializer) == LLVMConstantAggregateZeroValueKind) {
		return 0;
	}
	if (initializer && DynamicLLVM::LLVMGetValueKind(initializer) == LLVMConstantDataArrayValueKind) {
		auto word = DynamicLLVM::LLVMGetElementAsConstant(initializer, 0);
		if (word && DynamicLLVM::LLVMIsAConstantInt(word)) {
			return DynamicLLVM::LLVMConstIntGetZExtValue(word);
		}
	}
	throw ImpossibleResultID("constant sampler state is not an integer or an array of integers");
}

namespace {

// Whether `value`, or a constant expression built on it, is used by an instruction of `function`.
bool usedInFunction(LLVMValueRef value, LLVMValueRef function) {
	for (auto use = DynamicLLVM::LLVMGetFirstUse(value); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
		auto user = DynamicLLVM::LLVMGetUser(use);
		if (DynamicLLVM::LLVMGetValueKind(user) == LLVMInstructionValueKind) {
			if (DynamicLLVM::LLVMGetBasicBlockParent(DynamicLLVM::LLVMGetInstructionParent(user)) == function) {
				return true;
			}
		} else if (DynamicLLVM::LLVMIsConstant(user) && usedInFunction(user, function)) {
			return true;
		}
	}
	return false;
}

}

// MSL 3.2 lets a buffer, texture or sampler be bound at program scope, with the attribute an argument would have.
// AIR declares such a resource as a global variable, lists the global in !air.global_bindings together with the
// description an argument would have (with an index that is no argument's), and the code loads the resource from
// the global. Every such global the function loads becomes a parameter after the declared ones, described by that
// description, so the resource is bound and translated exactly like an argument. Two globals with one binding
// become two parameters with that binding.
void Iridium::AIR::Function::bindProgramScopeResources() {
	auto module = _module.get();
	auto count = DynamicLLVM::LLVMGetNamedMetadataNumOperands(module, "air.global_bindings");
	if (count == 0) {
		return;
	}
	std::vector<LLVMValueRef> entries(count);
	DynamicLLVM::LLVMGetNamedMetadataOperands(module, "air.global_bindings", entries.data());

	struct Binding {
		LLVMValueRef global;
		LLVMValueRef description;
		std::vector<LLVMValueRef> loads;
		LLVMTypeRef type;
	};
	std::vector<Binding> bindings;
	for (auto entry: entries) {
		// !{!"air.global_binding", <global>, <description>}
		std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(entry));
		DynamicLLVM::LLVMGetMDNodeOperands(entry, fields.data());
		Binding binding { nullptr, nullptr, {}, nullptr };
		bool tagged = false;
		for (auto field: fields) {
			if (!field) {
				continue;
			}
			if (DynamicLLVM::LLVMIsAMDString(field)) {
				tagged = tagged || llvmMDStringToStringView(field) == "air.global_binding";
			} else if (DynamicLLVM::LLVMIsAMDNode(field)) {
				binding.description = field;
			} else if (DynamicLLVM::LLVMGetValueKind(field) == LLVMGlobalVariableValueKind) {
				binding.global = field;
			}
		}
		if (!tagged || !binding.global || !binding.description) {
			throw ImpossibleResultID("malformed air.global_bindings entry");
		}

		auto valueType = DynamicLLVM::LLVMGlobalGetValueType(binding.global);
		for (auto use = DynamicLLVM::LLVMGetFirstUse(binding.global); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			bool instruction = DynamicLLVM::LLVMGetValueKind(user) == LLVMInstructionValueKind;
			if (instruction && DynamicLLVM::LLVMGetBasicBlockParent(DynamicLLVM::LLVMGetInstructionParent(user)) != _function) {
				continue;
			}
			if (!instruction) {
				if (DynamicLLVM::LLVMIsConstant(user) && !usedInFunction(user, _function)) {
					continue;
				}
				throw ImpossibleResultID("a resource bound at program scope is used through a constant expression");
			}
			// the global may hold the resource in a structure of one member, which is then loaded alone
			auto loadedType = DynamicLLVM::LLVMIsALoadInst(user) ? DynamicLLVM::LLVMTypeOf(user) : nullptr;
			auto heldType = valueType;
			while (loadedType && heldType != loadedType && DynamicLLVM::LLVMGetTypeKind(heldType) == LLVMStructTypeKind
				&& DynamicLLVM::LLVMCountStructElementTypes(heldType) == 1) {
				heldType = DynamicLLVM::LLVMStructGetTypeAtIndex(heldType, 0);
			}
			if (!loadedType || heldType != loadedType || (binding.type && binding.type != loadedType)) {
				throw ImpossibleResultID("a resource bound at program scope is used other than by loading it whole");
			}
			binding.type = loadedType;
			binding.loads.push_back(user);
		}
		if (!binding.loads.empty()) {
			bindings.push_back(std::move(binding));
		}
	}
	if (bindings.empty()) {
		return;
	}

	// a function with the extra parameters takes over the body, and the stage metadata is pointed at it
	auto functionType = DynamicLLVM::LLVMGlobalGetValueType(_function);
	auto declaredCount = DynamicLLVM::LLVMCountParamTypes(functionType);
	std::vector<LLVMTypeRef> parameterTypes(declaredCount);
	DynamicLLVM::LLVMGetParamTypes(functionType, parameterTypes.data());
	for (auto& binding: bindings) {
		parameterTypes.push_back(binding.type);
	}
	auto replacementType = DynamicLLVM::LLVMFunctionType(DynamicLLVM::LLVMGetReturnType(functionType), parameterTypes.data(),
		static_cast<unsigned>(parameterTypes.size()), DynamicLLVM::LLVMIsFunctionVarArg(functionType));
	auto replacement = DynamicLLVM::LLVMAddFunction(module, "", replacementType);
	while (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(_function)) {
		DynamicLLVM::LLVMRemoveBasicBlockFromParent(block);
		DynamicLLVM::LLVMAppendExistingBasicBlock(replacement, block);
	}
	for (unsigned i = 0; i < declaredCount; ++i) {
		DynamicLLVM::LLVMReplaceAllUsesWith(DynamicLLVM::LLVMGetParam(_function, i), DynamicLLVM::LLVMGetParam(replacement, i));
	}
	for (size_t i = 0; i < bindings.size(); ++i) {
		auto parameter = DynamicLLVM::LLVMGetParam(replacement, static_cast<unsigned>(declaredCount + i));
		for (auto load: bindings[i].loads) {
			DynamicLLVM::LLVMReplaceAllUsesWith(load, parameter);
			DynamicLLVM::LLVMInstructionEraseFromParent(load);
		}
		_programScopeBindings.push_back(bindings[i].description);
	}
	DynamicLLVM::LLVMReplaceAllUsesWith(_function, replacement);
	DynamicLLVM::LLVMDeleteFunction(_function);
	DynamicLLVM::LLVMSetValueName2(replacement, _name.data(), _name.size());
	_function = replacement;
}

static bool isBufferBindingKind(std::string_view kind) {
	return kind == "air.buffer" || kind == "air.indirect_buffer" || kind == "air.visible_function_table";
}

// The reflection information for a buffer, texture, sampler or vertex input parameter; other parameters
// (fragment stage inputs and built-ins) have none.
static std::optional<Iridium::ArgumentInfo> airArgumentInfo(LLVMValueRef parameterOperand) {
	auto info = airParameterOperands(parameterOperand);
	if (info.size() < 2 || !DynamicLLVM::LLVMIsAMDString(info[1])) {
		return std::nullopt;
	}

	Iridium::ArgumentInfo argument;
	auto kind = llvmMDStringToStringView(info[1]);
	// an argument buffer (air.indirect_buffer) is a buffer whose memory the function reads, see analyze()
	if (isBufferBindingKind(kind)) {
		argument.type = Iridium::BindingType::Buffer;
	} else if (kind == "air.texture") {
		argument.type = Iridium::BindingType::Texture;
	} else if (kind == "air.sampler") {
		argument.type = Iridium::BindingType::Sampler;
	} else if (kind == "air.vertex_input") {
		argument.type = Iridium::BindingType::VertexInput;
	} else {
		return std::nullopt;
	}

	auto integer = [](LLVMValueRef value) -> size_t {
		return DynamicLLVM::LLVMIsAConstantInt(value) ? DynamicLLVM::LLVMConstIntGetZExtValue(value) : 0;
	};
	auto string = [](LLVMValueRef value) {
		return DynamicLLVM::LLVMIsAMDString(value) ? std::string(llvmMDStringToStringView(value)) : std::string();
	};

	bool hasLocationIndex = false;
	LLVMValueRef structNode = nullptr;
	for (size_t i = 2; i + 1 < info.size(); ++i) {
		if (!info[i] || !DynamicLLVM::LLVMIsAMDString(info[i])) {
			continue;
		}
		auto key = llvmMDStringToStringView(info[i]);
		auto value = info[i + 1];
		if (key == "air.location_index") {
			argument.index = integer(value);
			hasLocationIndex = true;
		} else if (key == "air.arg_name") {
			argument.name = string(value);
		} else if (key == "air.arg_type_name") {
			argument.typeName = string(value);
		} else if (key == "air.arg_type_size") {
			argument.size = integer(value);
		} else if (key == "air.arg_type_align_size") {
			argument.alignment = integer(value);
		} else if (key == "air.struct_type_info" && value && DynamicLLVM::LLVMIsAMDNode(value)) {
			structNode = value;
		}
	}
	argument.access = airArgumentAccess(info);
	argument.active = std::none_of(info.begin(), info.end(), [](LLVMValueRef value) {
		return value && DynamicLLVM::LLVMIsAMDString(value)
			&& llvmMDStringToStringView(value) == "air.arg_unused";
	});
	if (argument.type == Iridium::BindingType::Buffer) {
		argument.bufferData = airValueType(argument.typeName, argument.size, argument.alignment, structNode);
		argument.bufferData.argumentBuffer = kind == "air.indirect_buffer";
		if (argument.bufferData.kind == Iridium::StructMemberInfo::Kind::Struct) {
			argument.members = argument.bufferData.children;
		}
	}
	for (size_t i = 0; i + 2 < info.size(); ++i) {
		if (info[i] && DynamicLLVM::LLVMIsAMDString(info[i])
			&& llvmMDStringToStringView(info[i]) == "air.location_index"
			&& info[i + 2] && DynamicLLVM::LLVMIsAConstantInt(info[i + 2])) {
			argument.arrayLength = DynamicLLVM::LLVMConstIntGetZExtValue(info[i + 2]);
			break;
		}
	}

	// A vertex attribute is identified by its location; there is no other index to fall back on.
	if (argument.type == Iridium::BindingType::VertexInput && !hasLocationIndex) {
		return std::nullopt;
	}

	return argument;
}

// Specialization IDs 0 to 2 are the threadgroup size of a kernel. The constant with Metal index N has SpecId
// firstFunctionConstantSpecializationID + N, and its "defined" flag the SpecId one range further.
static constexpr uint32_t firstFunctionConstantSpecializationID = 3;
static constexpr size_t maxFunctionConstantIndex = 65535;
// The stage-in region of a kernel, the origin and then the size, follows the function constants.
// The grid size a kernel keeps its threads inside (see FunctionInfo::gridSizeSpecializationIDs) follows the stage-in region.
static constexpr uint32_t firstStageInRegionSpecializationID = firstFunctionConstantSpecializationID + 2 * (maxFunctionConstantIndex + 1);
static constexpr uint32_t firstGridSizeSpecializationID = firstStageInRegionSpecializationID + 6;
// The second to fourth components of a vector function constant with Metal index N have the SpecIds from
// firstConstantComponentSpecializationID + 3 * N on; they follow the grid size.
static constexpr uint32_t firstConstantComponentSpecializationID = firstGridSizeSpecializationID + 3;
// The length of the threadgroup memory argument with Metal index N, in elements, has SpecId
// firstThreadgroupArgumentSpecializationID + N; they follow the vector components.
static constexpr uint32_t firstThreadgroupArgumentSpecializationID = firstConstantComponentSpecializationID + 3 * (maxFunctionConstantIndex + 1);
// An explicit imageblock's width, height and word count follow the threadgroup memory arguments.
static constexpr uint32_t imageblockWidthSpecializationID = firstThreadgroupArgumentSpecializationID + maxThreadgroupArgumentIndex + 1;
static constexpr uint32_t imageblockHeightSpecializationID = imageblockWidthSpecializationID + 1;
static constexpr uint32_t imageblockWordCountSpecializationID = imageblockHeightSpecializationID + 1;
// The sample count of the render pipeline (see FunctionInfo::numSamplesSpecializationID) follows the imageblock's constants.
static constexpr uint32_t numSamplesSpecializationID = imageblockWordCountSpecializationID + 1;

// Whether the function calls the threadgroup barrier, whose threads must all arrive and so cannot leave early.
static bool hasWorkgroupBarrier(LLVMValueRef function) {
	for (LLVMBasicBlockRef bb = DynamicLLVM::LLVMGetFirstBasicBlock(function); bb != nullptr; bb = DynamicLLVM::LLVMGetNextBasicBlock(bb)) {
		for (LLVMValueRef inst = DynamicLLVM::LLVMGetFirstInstruction(bb); inst != nullptr; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
				continue;
			}
			size_t len = 0;
			auto rawName = DynamicLLVM::LLVMGetValueName2(DynamicLLVM::LLVMGetCalledValue(inst), &len);
			if (rawName && std::string_view(rawName, len) == "air.wg.barrier") {
				return true;
			}
		}
	}
	return false;
}

// A set of the basic blocks of a function, a bit for each block's position in the function.
struct BlockSet {
	std::vector<uint64_t> words;

	explicit BlockSet(size_t blockCount = 0): words((blockCount + 63) / 64, 0) {}

	void insert(size_t index) { words[index >> 6] |= uint64_t(1) << (index & 63); }
	bool count(size_t index) const { return (words[index >> 6] >> (index & 63)) & 1; }
	size_t size() const {
		size_t total = 0;
		for (uint64_t word: words) {
			total += static_cast<size_t>(__builtin_popcountll(word));
		}
		return total;
	}
	void intersectWith(const BlockSet& other) {
		for (size_t i = 0; i < words.size(); ++i) {
			words[i] &= other.words[i];
		}
	}
	bool operator==(const BlockSet& other) const { return words == other.words; }
	bool operator!=(const BlockSet& other) const { return words != other.words; }
};

// Solves "set(block) = {block} + the intersection of set(n) over its neighbours n" to a fixed point, starting from
// the full set: the neighbours are the successors for the post-dominators and the predecessors for the dominators.
// Only the blocks of `universe` that are not roots are solved (a root's set is itself); a neighbour outside
// `universe` has the empty set. Blocks are numbered by position, and `neighbours` and `isRoot` are indexed by it.
static std::vector<BlockSet> solveBlockSets(size_t blockCount, const BlockSet& universe, const std::vector<std::vector<size_t>>& neighbours, const std::vector<bool>& isRoot) {
	std::vector<BlockSet> sets(blockCount, BlockSet(blockCount));
	for (size_t i = 0; i < blockCount; ++i) {
		if (!universe.count(i)) {
			continue;
		}
		if (isRoot[i]) {
			sets[i].insert(i);
		} else {
			sets[i] = universe;
		}
	}
	BlockSet next(blockCount);
	for (bool changed = true; changed;) {
		changed = false;
		for (size_t i = 0; i < blockCount; ++i) {
			if (!universe.count(i) || isRoot[i]) {
				continue;
			}
			next.words = universe.words;
			for (size_t neighbour: neighbours[i]) {
				next.intersectWith(sets[neighbour]);
			}
			next.insert(i);
			if (next != sets[i]) {
				sets[i].words = next.words;
				changed = true;
			}
		}
	}
	return sets;
}

// Argument-buffer members have their own resource descriptors inside air.struct_type_info.
static bool hasOrderedResource(LLVMValueRef descriptor) {
	std::vector<LLVMValueRef> pending { descriptor };
	std::unordered_set<LLVMValueRef> visited;
	while (!pending.empty()) {
		auto current = pending.back();
		pending.pop_back();
		if (!current || !DynamicLLVM::LLVMIsAMDNode(current) || !visited.insert(current).second) continue;
		auto info = airParameterOperands(current);
		if (info.size() >= 2 && info[1] && DynamicLLVM::LLVMIsAMDString(info[1])) {
			const auto kind = llvmMDStringToStringView(info[1]);
			if ((kind == "air.buffer" || kind == "air.indirect_buffer" || kind == "air.texture")
				&& hasAIMDFlag(current, "air.raster_order_group")) return true;
		}
		for (size_t i = 0; i + 1 < info.size(); ++i) {
			if (!info[i] || !DynamicLLVM::LLVMIsAMDString(info[i])) continue;
			const auto key = llvmMDStringToStringView(info[i]);
			if (key == "air.indirect_argument" || key == "air.struct_type_info") pending.push_back(info[i + 1]);
		}
	}
	return false;
}

bool Iridium::AIR::Function::usesRasterOrderGroups() const {
	if (_type != Type::Fragment) return false;
	constexpr char stage[] = "air.fragment";
	std::vector<LLVMValueRef> entries(DynamicLLVM::LLVMGetNamedMetadataNumOperands(_module.get(), stage));
	DynamicLLVM::LLVMGetNamedMetadataOperands(_module.get(), stage, entries.data());
	for (const auto entry: entries) {
		const auto fields = airParameterOperands(entry);
		if (fields.size() < 3 || fields[0] != _function || !fields[2]) continue;
		const auto parameters = airParameterOperands(fields[2]);
		if (std::any_of(parameters.begin(), parameters.end(), hasOrderedResource)) return true;
	}
	return false;
}

void Iridium::AIR::Function::analyze(SPIRV::Builder& builder, OutputInfo& outputInfo,
	StageInRegionBinding regionBinding) {
	TranslationBudget::currentFunction();
	// the binding (an index into funcInfo.bindings) of each variable that is a texture argument
	std::unordered_map<SPIRV::ResultID, size_t> textureBindingOfVariable;
	// The faces of a cube texture argument that is declared for sampling and is also read by coordinates: an image fetch
	// takes no cube image, so the argument is bound a second time, as the 2D array of its faces.
	std::unordered_map<LLVMValueRef, SPIRV::ResultID> cubeFaceVariables;
	//auto tmp = DynamicLLVM::LLVMPrintModuleToString(_module.get());
	//std::cout << "    " << tmp << std::endl;
	//DynamicLLVM::LLVMDisposeMessage(tmp);

	auto& funcInfo = outputInfo.functionInfos[_name];
	funcInfo.implicitImageblock = _implicitImageblock;
	if (_imageblock.global) {
		funcInfo.imageblock = FunctionInfo::ImageblockInfo {
			imageblockWidthSpecializationID,
			imageblockHeightSpecializationID,
			imageblockWordCountSpecializationID,
			_imageblock.elementSize,
		};
	}
	funcInfo.externalFunctions = _externalFunctions;
	funcInfo.callsThroughAddresses = _callsThroughAddresses;
	// the specialization constant that get_num_samples() reads
	auto numSamplesConstant = SPIRV::ResultIDInvalid;

	auto namedMD = DynamicLLVM::LLVMGetFirstNamedMetadata(_module.get());

	auto voidType = builder.declareType(SPIRV::Type(SPIRV::Type::VoidTag {}));
	auto funcType = builder.declareType(SPIRV::Type(SPIRV::Type::FunctionTag {}, voidType, {}, 8));
	auto funcID = builder.declareFunction(funcType);
	auto intType = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, true));
	auto ptrIntType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, intType, 8));
	auto floatTypeInst = SPIRV::Type(SPIRV::Type::FloatTag {}, 32);
	auto floatType = builder.declareType(floatTypeInst);
	auto vec4Type = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 4, floatType));
	auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
	auto uvec3Type = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 3, u32Type));

	SPIRV::ResultID perVertexVar = SPIRV::ResultIDInvalid;
	SPIRV::ResultID pointSizeVar = SPIRV::ResultIDInvalid;
	SPIRV::ResultID vertexIndexVar = SPIRV::ResultIDInvalid;
	SPIRV::ResultID fragCoordVar = SPIRV::ResultIDInvalid;
	SPIRV::ResultID uboPointersVar = SPIRV::ResultIDInvalid;
	SPIRV::ResultID computeLocalSizeX = SPIRV::ResultIDInvalid;
	SPIRV::ResultID computeLocalSizeY = SPIRV::ResultIDInvalid;
	SPIRV::ResultID computeLocalSizeZ = SPIRV::ResultIDInvalid;
	SPIRV::ResultID globalInvocationIdVar = SPIRV::ResultIDInvalid;
	SPIRV::ResultID objectGridVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshPrimitiveCountVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID taskPayloadVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshPositionVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshPrimitiveIndicesVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshPrimitiveIndicesStagingVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshPrimitiveIndexElementType = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshCullVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshCullStagingVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshLayerVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshViewportVariable = SPIRV::ResultIDInvalid;
	SPIRV::ResultID meshPrimitiveIdVariable = SPIRV::ResultIDInvalid;
	std::unordered_map<uint32_t, SPIRV::ResultID> meshVertexVariables;
	std::unordered_map<uint32_t, SPIRV::ResultID> meshPrimitiveVariables;
	uint32_t meshMaxVertices = 0;
	uint32_t meshMaxPrimitives = 0;
	uint32_t meshIndicesPerPrimitive = 0;
	bool meshHasCullOutput = false;
	std::unordered_map<uint32_t, SPIRV::ResultID> computeInputVars;
	std::unordered_map<uint32_t, SPIRV::ResultID> stageIntegerInputVars;
	struct PatchControlPointInput {
		SPIRV::ResultID valueType;
		SPIRV::ResultID interfaceType;
		SPIRV::ResultID variable;
	};
	std::vector<PatchControlPointInput> patchControlPointInputs;
	uint32_t nextPatchBuiltinLocation = 0;
	bool postTessellationVertex = false;

	// The Input variable of a compute built-in, declared on first use.
	auto computeInput = [&](SPIRV::BuiltinID builtin, SPIRV::ResultID valueType) {
		auto [it, inserted] = computeInputVars.try_emplace(static_cast<uint32_t>(builtin), SPIRV::ResultIDInvalid);
		if (inserted) {
			auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, valueType, 8));
			it->second = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::Input);
			builder.addDecoration(it->second, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(builtin) } });
			if (funcInfo.type == FunctionType::Fragment) {
				builder.addDecoration(it->second, SPIRV::Decoration { SPIRV::DecorationType::Flat });
			}
			builder.referenceGlobalVariable(it->second);
		}
		return builder.encodeLoad(valueType, it->second);
	};
	auto stageIntegerInput = [&](SPIRV::BuiltinID builtin, std::optional<SPIRV::Capability> capability, bool arrayOfOne) {
		auto [it, inserted] = stageIntegerInputVars.try_emplace(static_cast<uint32_t>(builtin), SPIRV::ResultIDInvalid);
		if (inserted) {
			auto variableType = u32Type;
			if (arrayOfOne) {
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, u32Type, 1, sizeof(uint32_t), alignof(uint32_t));
				arrayType.layoutFree = true;
				variableType = builder.declareType(arrayType);
			}
			auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, variableType, 8));
			it->second = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::Input);
			builder.addDecoration(it->second, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(builtin) } });
			if (funcInfo.type == FunctionType::Fragment) {
				builder.addDecoration(it->second, SPIRV::Decoration { SPIRV::DecorationType::Flat });
			}
			builder.referenceGlobalVariable(it->second);
			if (capability) builder.requireCapability(*capability);
		}
		if (!arrayOfOne) return builder.encodeLoad(u32Type, it->second);
		auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, u32Type, 8));
		auto pointer = builder.encodeAccessChain(pointerType, it->second, { builder.declareConstantScalar<uint32_t>(0) });
		return builder.encodeLoad(u32Type, pointer);
	};
	// a 32-bit built-in as the integer type of a parameter, which may be narrower or wider. OpUConvert's result is
	// unsigned, while the parameter's type, like every integer type from LLVM, is signed.
	auto asParameterType = [&](SPIRV::ResultID value, SPIRV::ResultID type) {
		if (builder.reverseLookupType(type)->scalarWidth != 32) {
			value = builder.encodeUConvert(type, value);
		}
		return builder.lookupResultType(value) == type ? value : builder.encodeBitcast(type, value);
	};

	auto firstLabelID = builder.beginFunction(funcID.id);

	// within this node, operand 0 refers to the vertex function,
	// operand 1 contains information about the function's return value,
	// and operand 2 contains information about the function's parameters.
	std::vector<LLVMValueRef> rootInfoOperands;
	const char* stages[] = { "air.vertex", "air.fragment", "air.kernel", "air.object", "air.mesh" };
	size_t selectedStage = SIZE_MAX;
	for (size_t stage = 0; stage < std::size(stages); ++stage) {
		auto count = DynamicLLVM::LLVMGetNamedMetadataNumOperands(_module.get(), stages[stage]);
		std::vector<LLVMValueRef> entries(count);
		DynamicLLVM::LLVMGetNamedMetadataOperands(_module.get(), stages[stage], entries.data());
		for (auto entry : entries) {
			auto fields = DynamicLLVM::LLVMGetMDNodeNumOperands(entry);
			if (!fields) continue;
			std::vector<LLVMValueRef> info(fields);
			DynamicLLVM::LLVMGetMDNodeOperands(entry, info.data());
			if (info[0] != _function) continue;
			if (fields < 3 || selectedStage != SIZE_MAX || !info[1] || !info[2]) {
				throw ImpossibleResultID("entry function has malformed or duplicate stage metadata");
			}
			selectedStage = stage;
			rootInfoOperands = std::move(info);
		}
	}
	if (selectedStage == SIZE_MAX) {
		throw ImpossibleResultID("entry function has no matching stage metadata");
	}
	std::vector<LLVMValueRef> returnValueOperands(DynamicLLVM::LLVMGetMDNodeNumOperands(rootInfoOperands[1]));
	DynamicLLVM::LLVMGetMDNodeOperands(rootInfoOperands[1], returnValueOperands.data());
	std::vector<LLVMValueRef> parameterOperands(DynamicLLVM::LLVMGetMDNodeNumOperands(rootInfoOperands[2]));
	DynamicLLVM::LLVMGetMDNodeOperands(rootInfoOperands[2], parameterOperands.data());
	auto isMarked = [](LLVMValueRef descriptor, std::string_view mark) {
		std::vector<LLVMValueRef> info(DynamicLLVM::LLVMGetMDNodeNumOperands(descriptor));
		DynamicLLVM::LLVMGetMDNodeOperands(descriptor, info.data());
		return std::any_of(info.begin(), info.end(), [mark](LLVMValueRef value) {
			return DynamicLLVM::LLVMIsAMDString(value) && llvmMDStringToStringView(value) == mark;
		});
	};
	const bool ordered = selectedStage == 1
		&& std::any_of(parameterOperands.begin(), parameterOperands.end(), hasOrderedResource);
	if (ordered) builder.setMemoryModel(SPIRV::MemoryModel::Vulkan);
	const bool perSample = selectedStage == 1 && std::any_of(parameterOperands.begin(), parameterOperands.end(),
		[&](LLVMValueRef descriptor) {
			return airParameterKind(airParameterOperands(descriptor)) == "air.sample_id"
				|| isMarked(descriptor, "air.sample");
		});
	auto entryFunction = ordered ? builder.declareFunction(funcType) : funcID;
	LLVMValueRef patch = nullptr;
	if (selectedStage == 0) {
		for (size_t i = 3; i < rootInfoOperands.size(); ++i) {
			auto operand = rootInfoOperands[i];
			if (!operand || !DynamicLLVM::LLVMIsAMDNode(operand)) continue;
			std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(operand));
			DynamicLLVM::LLVMGetMDNodeOperands(operand, fields.data());
			if (!fields.empty() && fields[0] && DynamicLLVM::LLVMIsAMDString(fields[0])
				&& llvmMDStringToStringView(fields[0]) == "air.patch") {
				if (patch) {
					throw ImpossibleResultID("entry function has duplicate patch metadata");
				}
				patch = operand;
			}
		}
	}
	if (patch) {
		std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(patch));
		DynamicLLVM::LLVMGetMDNodeOperands(patch, fields.data());
		if (fields.size() < 2 || !fields[0] || !DynamicLLVM::LLVMIsAMDString(fields[0])
			|| llvmMDStringToStringView(fields[0]) != "air.patch" || !fields[1] || !DynamicLLVM::LLVMIsAMDString(fields[1])) {
			throw ImpossibleResultID("entry function has malformed patch metadata");
		}
		auto topology = llvmMDStringToStringView(fields[1]);
		funcInfo.patchTopology = topology == "triangle" ? PatchTopology::Triangle
			: topology == "quad" ? PatchTopology::Quad : PatchTopology::None;
		if (funcInfo.patchTopology == PatchTopology::None) {
			throw ImpossibleResultID("entry function has an unknown patch topology");
		}
		if (fields.size() > 2) {
			if (fields.size() != 4 || !fields[2] || !DynamicLLVM::LLVMIsAMDString(fields[2])
				|| llvmMDStringToStringView(fields[2]) != "air.patch_control_point" || !fields[3]
				|| !DynamicLLVM::LLVMIsAConstantInt(fields[3])) {
				throw ImpossibleResultID("entry function has malformed patch control-point metadata");
			}
			funcInfo.patchControlPointCount = DynamicLLVM::LLVMConstIntGetZExtValue(fields[3]);
			if (funcInfo.patchControlPointCount < 1 || funcInfo.patchControlPointCount > 32) {
				throw ImpossibleResultID("patch control-point count is outside 1 to 32");
			}
		}
		postTessellationVertex = true;
	}

	if (selectedStage == 0) {
		funcInfo.type = postTessellationVertex ? FunctionType::PostTessellationVertex : FunctionType::Vertex;

		builder.addEntryPoint(SPIRV::EntryPoint {
			postTessellationVertex ? SPIRV::ExecutionModel::TessellationEvaluation : SPIRV::ExecutionModel::Vertex,
			entryFunction.id,
			_name,
			{},
		});
		if (postTessellationVertex) {
			builder.requireCapability(SPIRV::Capability::Tessellation);
			builder.addExecutionMode(funcID.id, { funcInfo.patchTopology == PatchTopology::Triangle
				? SPIRV::ExecutionMode::Triangles : SPIRV::ExecutionMode::Quads, false, {} });
			builder.addExecutionMode(funcID.id, { SPIRV::ExecutionMode::SpacingEqual, false, {} });
			builder.addExecutionMode(funcID.id, { SPIRV::ExecutionMode::VertexOrderCw, false, {} });
		}

		// declare the GLSL PerVertex structure. An output interface block carries no explicit layout.
		std::unordered_set<SPIRV::Decoration> positionDecorations {
			SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::Position) } },
		};
		if (std::any_of(returnValueOperands.begin(), returnValueOperands.end(), [&](LLVMValueRef descriptor) {
			return isMarked(descriptor, "air.position") && isMarked(descriptor, "air.invariant");
		})) {
			positionDecorations.insert(SPIRV::Decoration { SPIRV::DecorationType::Invariant });
		}
		SPIRV::Type perVertexStructInst(SPIRV::Type::StructureTag {}, {
			SPIRV::Type::Member {
				vec4Type,
				0,
				std::move(positionDecorations),
			},
			// TODO: declare the rest of the structure
		}, floatTypeInst.size * 4, floatTypeInst.alignment);
		perVertexStructInst.layoutFree = true;
		auto perVertexStructType = builder.declareType(perVertexStructInst);
		auto perVertexStructPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, perVertexStructType, 8));
		perVertexVar = builder.addGlobalVariable(perVertexStructPtrType, SPIRV::StorageClass::Output);

		builder.addDecoration(perVertexStructType, SPIRV::Decoration { SPIRV::DecorationType::Block });

		builder.referenceGlobalVariable(perVertexVar);

		if (!postTessellationVertex) {
			// Indium can draw points with any vertex function, and Vulkan then requires the point size to be
			// written. Metal's default point size is 1.
			auto pointSizePtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, floatType, 8));
			pointSizeVar = builder.addGlobalVariable(pointSizePtrType, SPIRV::StorageClass::Output);
			builder.addDecoration(pointSizeVar, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::PointSize) } });
			builder.referenceGlobalVariable(pointSizeVar);
			builder.encodeStore(pointSizeVar, builder.declareConstantScalar<float>(1.0f));

			vertexIndexVar = builder.addGlobalVariable(ptrIntType, SPIRV::StorageClass::Input);
			builder.addDecoration(vertexIndexVar, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::VertexIndex) } });
			builder.referenceGlobalVariable(vertexIndexVar);
		}

	} else if (selectedStage == 1) {
		// this is a fragment shader

		funcInfo.type = FunctionType::Fragment;

		builder.addEntryPoint(SPIRV::EntryPoint {
			SPIRV::ExecutionModel::Fragment,
			entryFunction.id,
			_name,
			{},
		});
		if (ordered) {
			builder.requireExtension("SPV_EXT_fragment_shader_interlock");
			builder.requireCapability(perSample ? SPIRV::Capability::FragmentShaderSampleInterlockEXT
				: SPIRV::Capability::FragmentShaderPixelInterlockEXT);
			builder.addExecutionMode(entryFunction.id, { perSample
				? SPIRV::ExecutionMode::SampleInterlockOrderedEXT
				: SPIRV::ExecutionMode::PixelInterlockOrderedEXT, false, {} });
		}
		for (size_t i = 3; i < rootInfoOperands.size(); ++i) {
			if (rootInfoOperands[i] && DynamicLLVM::LLVMIsAMDString(rootInfoOperands[i])
				&& llvmMDStringToStringView(rootInfoOperands[i]) == "early_fragment_tests") {
				builder.addExecutionMode(entryFunction.id, { SPIRV::ExecutionMode::EarlyFragmentTests, false, {} });
			}
		}

		// declare the fragment coordinate input variable
		auto ptrVec4Type = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, vec4Type, 8));
		fragCoordVar = builder.addGlobalVariable(ptrVec4Type, SPIRV::StorageClass::Input);

		builder.addDecoration(fragCoordVar, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::FragCoord) } });

		builder.referenceGlobalVariable(fragCoordVar);

	} else if (selectedStage == 2) {
		// this is a "kernel" (compute shader)

		funcInfo.type = FunctionType::Kernel;

		// declare the local size specialized constants
		computeLocalSizeX = builder.declareConstantScalar<uint32_t>(0, 0);
		computeLocalSizeY = builder.declareConstantScalar<uint32_t>(0, 1);
		computeLocalSizeZ = builder.declareConstantScalar<uint32_t>(0, 2);

		// declare the entry point
		builder.addEntryPoint(SPIRV::EntryPoint {
			SPIRV::ExecutionModel::GLCompute,
			entryFunction.id,
			_name,
			{},
			{
				{ SPIRV::ExecutionMode::LocalSizeId, true, {
					computeLocalSizeX,
					computeLocalSizeY,
					computeLocalSizeZ,
				} },
			},
		});

		// declare the various global/local/subgroup ids and indices
		auto ptrUVec3Type = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, uvec3Type, 8));
		globalInvocationIdVar = builder.addGlobalVariable(ptrUVec3Type, SPIRV::StorageClass::Input);

		builder.addDecoration(globalInvocationIdVar, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::GlobalInvocationId) } });

		builder.referenceGlobalVariable(globalInvocationIdVar);

		// the operands after the parameters describe the kernel as a whole, each a node of a key and its value.
		// air.max_work_group_size is the limit MSL's [[max_total_threads_per_threadgroup(N)]] sets.
		for (size_t i = 3; i < rootInfoOperands.size(); ++i) {
			auto attribute = rootInfoOperands[i];
			if (!attribute || DynamicLLVM::LLVMGetValueKind(attribute) != LLVMMetadataAsValueValueKind || DynamicLLVM::LLVMIsAMDString(attribute)) {
				continue;
			}
			std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(attribute));
			DynamicLLVM::LLVMGetMDNodeOperands(attribute, fields.data());
			if (fields.empty() || !fields[0] || !DynamicLLVM::LLVMIsAMDString(fields[0]) || llvmMDStringToStringView(fields[0]) != "air.max_work_group_size") {
				continue;
			}
			if (fields.size() != 2 || !fields[1] || !DynamicLLVM::LLVMIsAConstantInt(fields[1]) ||
				DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(fields[1])) != 32) {
				throw ImpossibleResultID("air.max_work_group_size is not a 32-bit integer");
			}
			funcInfo.maxTotalThreadsPerThreadgroup = DynamicLLVM::LLVMConstIntGetZExtValue(fields[1]);
			if (funcInfo.maxTotalThreadsPerThreadgroup == 0) {
				throw ImpossibleResultID("air.max_work_group_size is 0");
			}
		}
	} else if (selectedStage == 3 || selectedStage == 4) {
		const bool object = selectedStage == 3;
		funcInfo.type = object ? FunctionType::Object : FunctionType::Mesh;
		builder.requireCapability(SPIRV::Capability::MeshShadingEXT);
		builder.requireExtension("SPV_EXT_mesh_shader");

		computeLocalSizeX = builder.declareConstantScalar<uint32_t>(0, 0);
		computeLocalSizeY = builder.declareConstantScalar<uint32_t>(0, 1);
		computeLocalSizeZ = builder.declareConstantScalar<uint32_t>(0, 2);
		builder.addEntryPoint(SPIRV::EntryPoint {
			object ? SPIRV::ExecutionModel::TaskEXT : SPIRV::ExecutionModel::MeshEXT,
			funcID.id,
			_name,
			{},
			{
				{ SPIRV::ExecutionMode::LocalSizeId, true, {
					computeLocalSizeX, computeLocalSizeY, computeLocalSizeZ,
				} },
			},
		});
		auto ptrUVec3Type = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, uvec3Type, 8));
		globalInvocationIdVar = builder.addGlobalVariable(ptrUVec3Type, SPIRV::StorageClass::Input);
		builder.addDecoration(globalInvocationIdVar, SPIRV::Decoration { SPIRV::DecorationType::Builtin,
			{ static_cast<uint32_t>(SPIRV::BuiltinID::GlobalInvocationId) } });
		builder.referenceGlobalVariable(globalInvocationIdVar);
		for (size_t i = 3; i < rootInfoOperands.size(); ++i) {
			auto attribute = rootInfoOperands[i];
			if (!attribute || DynamicLLVM::LLVMGetValueKind(attribute) != LLVMMetadataAsValueValueKind
				|| DynamicLLVM::LLVMIsAMDString(attribute)) continue;
			std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(attribute));
			DynamicLLVM::LLVMGetMDNodeOperands(attribute, fields.data());
			if (fields.size() == 2 && fields[0] && DynamicLLVM::LLVMIsAMDString(fields[0])
				&& llvmMDStringToStringView(fields[0]) == "air.max_work_group_size"
				&& fields[1] && DynamicLLVM::LLVMIsAConstantInt(fields[1])) {
				funcInfo.maxTotalThreadsPerThreadgroup = DynamicLLVM::LLVMConstIntGetZExtValue(fields[1]);
				if (!funcInfo.maxTotalThreadsPerThreadgroup) throw ImpossibleResultID("air.max_work_group_size is 0");
			}
		}

		if (object) {
			SPIRV::Type gridType(SPIRV::Type::ArrayTag {}, u32Type, 3, 3 * sizeof(uint32_t), alignof(uint32_t));
			gridType.layoutFree = true;
			auto array = builder.declareType(gridType);
			auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Workgroup, array, 8));
			objectGridVariable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Workgroup);
			builder.referenceGlobalVariable(objectGridVariable);
			auto elementPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Workgroup, u32Type, 8));
			auto boolType = builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {}));
			auto first = builder.encodeOp(SPIRV::Opcode::IEqual, boolType, {
				computeInput(SPIRV::BuiltinID::LocalInvocationIndex, u32Type), builder.declareConstantScalar<uint32_t>(0),
			});
			auto initialize = builder.reserveResultID();
			auto initialized = builder.reserveResultID();
			builder.encodeSelectionMerge(initialized);
			builder.encodeBranchConditional(first, initialize, initialized);
			builder.insertLabel(initialize);
			for (uint32_t component = 0; component < 3; ++component) {
				auto element = builder.encodeAccessChain(elementPointer, objectGridVariable,
					{ builder.declareConstantScalar<uint32_t>(component) });
				builder.encodeStore(element, builder.declareConstantScalar<uint32_t>(0));
			}
			builder.encodeBranch(initialized);
			builder.insertLabel(initialized);
			builder.encodeOpWithoutResult(SPIRV::Opcode::ControlBarrier, {
				builder.declareConstantScalar<uint32_t>(2), builder.declareConstantScalar<uint32_t>(2),
				builder.declareConstantScalar<uint32_t>(0x108),
			});

			for (size_t i = 3; i < rootInfoOperands.size(); ++i) {
				auto attribute = rootInfoOperands[i];
				if (!attribute || DynamicLLVM::LLVMGetValueKind(attribute) != LLVMMetadataAsValueValueKind
					|| DynamicLLVM::LLVMIsAMDString(attribute)) continue;
				std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(attribute));
				DynamicLLVM::LLVMGetMDNodeOperands(attribute, fields.data());
				if (fields.size() == 2 && fields[0] && DynamicLLVM::LLVMIsAMDString(fields[0])
					&& llvmMDStringToStringView(fields[0]) == "air.max_mesh_work_groups"
					&& fields[1] && DynamicLLVM::LLVMIsAConstantInt(fields[1])) {
					funcInfo.maxTotalThreadgroupsPerMeshGrid = DynamicLLVM::LLVMConstIntGetZExtValue(fields[1]);
				}
			}
		} else {
			std::vector<LLVMValueRef> parameters(DynamicLLVM::LLVMGetMDNodeNumOperands(rootInfoOperands[2]));
			DynamicLLVM::LLVMGetMDNodeOperands(rootInfoOperands[2], parameters.data());
			LLVMValueRef meshInfo = nullptr;
			for (auto parameter: parameters) {
				auto info = airParameterOperands(parameter);
				if (airParameterKind(info) == "air.mesh" && info.size() > 2) {
					meshInfo = info[2];
					break;
				}
			}
			if (!meshInfo) throw ImpossibleResultID("mesh function has no air.mesh parameter");
			std::vector<LLVMValueRef> info(DynamicLLVM::LLVMGetMDNodeNumOperands(meshInfo));
			DynamicLLVM::LLVMGetMDNodeOperands(meshInfo, info.data());
			if (info.size() != 6 || !info[0] || !DynamicLLVM::LLVMIsAMDString(info[0])
				|| llvmMDStringToStringView(info[0]) != "air.mesh_type_info"
				|| !DynamicLLVM::LLVMIsAConstantInt(info[3]) || !DynamicLLVM::LLVMIsAConstantInt(info[4])
				|| !info[5] || !DynamicLLVM::LLVMIsAMDString(info[5])) {
				throw ImpossibleResultID("air.mesh_type_info is malformed");
			}
			meshMaxVertices = DynamicLLVM::LLVMConstIntGetZExtValue(info[3]);
			meshMaxPrimitives = DynamicLLVM::LLVMConstIntGetZExtValue(info[4]);
			if (!meshMaxVertices || !meshMaxPrimitives) throw ImpossibleResultID("mesh output limits are zero");

			auto arrayVariable = [&](SPIRV::ResultID element, uint32_t count) {
				auto elementInfo = *builder.reverseLookupType(element);
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, element, count,
					allocationSize(elementInfo) * count, elementInfo.alignment);
				arrayType.layoutFree = true;
				auto array = builder.declareType(arrayType);
				auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, array, 8));
				auto variable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Output);
				builder.referenceGlobalVariable(variable);
				return variable;
			};
			meshPositionVariable = arrayVariable(vec4Type, meshMaxVertices);
			builder.addDecoration(meshPositionVariable, SPIRV::Decoration { SPIRV::DecorationType::Builtin,
				{ static_cast<uint32_t>(SPIRV::BuiltinID::Position) } });

			auto topology = llvmMDStringToStringView(info[5]);
			SPIRV::BuiltinID indicesBuiltin;
			SPIRV::ExecutionMode topologyMode;
			if (topology == "air.point") {
				meshIndicesPerPrimitive = 1;
				indicesBuiltin = SPIRV::BuiltinID::PrimitivePointIndicesEXT;
				topologyMode = SPIRV::ExecutionMode::OutputPoints;
			} else if (topology == "air.line") {
				meshIndicesPerPrimitive = 2;
				indicesBuiltin = SPIRV::BuiltinID::PrimitiveLineIndicesEXT;
				topologyMode = SPIRV::ExecutionMode::OutputLinesEXT;
			} else if (topology == "air.triangle") {
				meshIndicesPerPrimitive = 3;
				indicesBuiltin = SPIRV::BuiltinID::PrimitiveTriangleIndicesEXT;
				topologyMode = SPIRV::ExecutionMode::OutputTrianglesEXT;
			} else {
				throw ImpossibleResultID("unknown mesh topology " + std::string(topology));
			}
			auto indexElement = meshIndicesPerPrimitive == 1 ? u32Type
				: builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, meshIndicesPerPrimitive, u32Type));
			meshPrimitiveIndexElementType = indexElement;
			meshPrimitiveIndicesVariable = arrayVariable(indexElement, meshMaxPrimitives);
			builder.addDecoration(meshPrimitiveIndicesVariable, SPIRV::Decoration { SPIRV::DecorationType::Builtin,
				{ static_cast<uint32_t>(indicesBuiltin) } });
			SPIRV::Type indicesStagingType(SPIRV::Type::ArrayTag {}, u32Type,
				meshMaxPrimitives * meshIndicesPerPrimitive,
				meshMaxPrimitives * meshIndicesPerPrimitive * sizeof(uint32_t), alignof(uint32_t));
			indicesStagingType.layoutFree = true;
			auto indicesStagingArray = builder.declareType(indicesStagingType);
			auto indicesStagingPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Workgroup, indicesStagingArray, 8));
			meshPrimitiveIndicesStagingVariable = builder.addGlobalVariable(indicesStagingPointer,
				SPIRV::StorageClass::Workgroup);
			builder.referenceGlobalVariable(meshPrimitiveIndicesStagingVariable);
			funcInfo.meshSharedMemoryLength = meshMaxPrimitives * (meshIndicesPerPrimitive + 1) * sizeof(uint32_t);

			auto primitiveCountPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Workgroup, u32Type, 8));
			meshPrimitiveCountVariable = builder.addGlobalVariable(primitiveCountPointer, SPIRV::StorageClass::Workgroup);
			builder.referenceGlobalVariable(meshPrimitiveCountVariable);
			SPIRV::Type cullStagingType(SPIRV::Type::ArrayTag {}, u32Type, meshMaxPrimitives,
				meshMaxPrimitives * sizeof(uint32_t), alignof(uint32_t));
			cullStagingType.layoutFree = true;
			auto cullStagingArray = builder.declareType(cullStagingType);
			auto cullStagingPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Workgroup, cullStagingArray, 8));
			meshCullStagingVariable = builder.addGlobalVariable(cullStagingPointer, SPIRV::StorageClass::Workgroup);
			builder.referenceGlobalVariable(meshCullStagingVariable);
			auto boolType = builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {}));
			auto first = builder.encodeOp(SPIRV::Opcode::IEqual, boolType, {
				computeInput(SPIRV::BuiltinID::LocalInvocationIndex, u32Type), builder.declareConstantScalar<uint32_t>(0),
			});
			auto initialize = builder.reserveResultID();
			auto initialized = builder.reserveResultID();
			builder.encodeSelectionMerge(initialized);
			builder.encodeBranchConditional(first, initialize, initialized);
			builder.insertLabel(initialize);
			builder.encodeStore(meshPrimitiveCountVariable, builder.declareConstantScalar<uint32_t>(0));
			builder.encodeStore(meshCullStagingVariable, builder.declareNullValue(cullStagingArray));
			builder.encodeStore(meshPrimitiveIndicesStagingVariable, builder.declareNullValue(indicesStagingArray));
			builder.encodeBranch(initialized);
			builder.insertLabel(initialized);
			builder.encodeOpWithoutResult(SPIRV::Opcode::ControlBarrier, {
				builder.declareConstantScalar<uint32_t>(2), builder.declareConstantScalar<uint32_t>(2),
				builder.declareConstantScalar<uint32_t>(0x108),
			});

			builder.addExecutionMode(funcID.id, { SPIRV::ExecutionMode::OutputVertices, false, { meshMaxVertices } });
			builder.addExecutionMode(funcID.id, { SPIRV::ExecutionMode::OutputPrimitivesEXT, false, { meshMaxPrimitives } });
			builder.addExecutionMode(funcID.id, { topologyMode, false, {} });

			auto declareCullVariable = [&]() {
				auto boolType = builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {}));
				SPIRV::Type blockType(SPIRV::Type::StructureTag {}, {
					SPIRV::Type::Member { boolType, 0, {
						SPIRV::Decoration { SPIRV::DecorationType::Builtin,
							{ static_cast<uint32_t>(SPIRV::BuiltinID::CullPrimitiveEXT) } },
						SPIRV::Decoration { SPIRV::DecorationType::PerPrimitiveEXT },
					} },
				}, 1, 1);
				blockType.layoutFree = true;
				auto block = builder.declareType(blockType);
				builder.addDecoration(block, SPIRV::Decoration { SPIRV::DecorationType::Block });
				return arrayVariable(block, meshMaxPrimitives);
			};
			uint32_t nextPrimitiveLocation = 0;
			auto declareFields = [&](LLVMValueRef list, bool primitive) {
				std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(list));
				DynamicLLVM::LLVMGetMDNodeOperands(list, fields.data());
				for (auto descriptor: fields) {
					std::vector<LLVMValueRef> field(DynamicLLVM::LLVMGetMDNodeNumOperands(descriptor));
					DynamicLLVM::LLVMGetMDNodeOperands(descriptor, field.data());
					if (field.empty() || !field[0] || !DynamicLLVM::LLVMIsAMDString(field[0])) continue;
					auto kind = llvmMDStringToStringView(field[0]);
					if (kind == "air.position") continue;
					SPIRV::ResultID variable = SPIRV::ResultIDInvalid;
					SPIRV::BuiltinID builtin {};
					bool isBuiltin = true;
					if (kind == "air.primitive_culled") {
						variable = declareCullVariable();
						meshCullVariable = variable;
						meshHasCullOutput = true;
						isBuiltin = false;
					} else if (kind == "air.render_target_array_index" || kind == "air.viewport_array_index" || kind == "air.primitive_id") {
						variable = arrayVariable(u32Type, meshMaxPrimitives);
						builtin = kind == "air.render_target_array_index" ? SPIRV::BuiltinID::Layer
							: kind == "air.viewport_array_index" ? SPIRV::BuiltinID::ViewportIndex : SPIRV::BuiltinID::PrimitiveId;
						(kind == "air.render_target_array_index" ? meshLayerVariable
							: kind == "air.viewport_array_index" ? meshViewportVariable : meshPrimitiveIdVariable) = variable;
					} else if (kind == "air.mesh_vertex_data" || kind == "air.mesh_primitive_data") {
						if (field.size() < 2 || !DynamicLLVM::LLVMIsAConstantInt(field[1])) throw ImpossibleResultID("mesh output has no location");
						auto typeNode = findAIMDValue(descriptor, "air.arg_type_name");
						if (!typeNode) throw ImpossibleResultID("mesh output has no type");
						auto type = spirvTypeForAIRTypeName(builder, _module.get(), llvmMDStringToStringView(typeNode));
						uint32_t location = DynamicLLVM::LLVMConstIntGetZExtValue(field[1]);
						uint32_t outputLocation = primitive ? nextPrimitiveLocation : location;
						variable = arrayVariable(type, primitive ? meshMaxPrimitives : meshMaxVertices);
						builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Location, { outputLocation } });
						(primitive ? meshPrimitiveVariables : meshVertexVariables)[location] = variable;
						auto typeInfo = *builder.reverseLookupType(type);
						uint32_t locationCount = typeInfo.backingType == SPIRV::Type::BackingType::Matrix
							? static_cast<uint32_t>(typeInfo.entryCount) : 1;
						if (primitive) nextPrimitiveLocation += locationCount;
						else nextPrimitiveLocation = std::max(nextPrimitiveLocation, location + locationCount);
						isBuiltin = false;
						std::string varyingName, varyingType;
						if (airGeneratedVarying(descriptor, varyingName, varyingType)) {
							funcInfo.stageInterface.push_back({ varyingName, varyingType, outputLocation, primitive });
						}
					} else {
						throw ImpossibleResultID("unsupported mesh output " + std::string(kind));
					}
					if (isBuiltin) builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Builtin,
						{ static_cast<uint32_t>(builtin) } });
					// CullPrimitiveEXT is a member of a built-in block, so its member already carries PerPrimitiveEXT.
					if (primitive && kind != "air.primitive_culled") {
						builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::PerPrimitiveEXT });
					}
				}
			};
			declareFields(info[1], false);
			declareFields(info[2], true);
			if (meshCullVariable == SPIRV::ResultIDInvalid) {
				meshCullVariable = declareCullVariable();
			}

			// Vulkan makes every mesh output written before OpSetMeshOutputsEXT undefined. Metal lets the
			// primitive count be set after the other outputs, so expose the declared maxima first and cull
			// the primitives past Metal's final count at the common exit.
			builder.encodeOpWithoutResult(SPIRV::Opcode::SetMeshOutputsEXT, {
				builder.declareConstantScalar<uint32_t>(meshMaxVertices),
				builder.declareConstantScalar<uint32_t>(meshMaxPrimitives),
			});
		}
	}

	// TODO: inspect the output of some more compiled shaders; the current code is only valid for
	//       shaders that return simple structures, vectors, or scalars as outputs.

	// SPIR-V doesn't allow structures to have a storage class of "output", so
	// if the function returns a structure, we need to separate the components
	// into separate output variables.

	// With opaque pointers LLVMTypeOf(_function) is just "ptr", and
	// LLVMGetElementType on that returns null, which used to segfault in
	// LLVMGetReturnType below. LLVMGlobalGetValueType is the correct way to
	// get a global's or function's own type.
	auto llfuncType = DynamicLLVM::LLVMGlobalGetValueType(_function);
	auto funcRetType = DynamicLLVM::LLVMGetReturnType(llfuncType);
	std::vector<LLVMTypeRef> funcParamTypes(DynamicLLVM::LLVMCountParamTypes(llfuncType));
	DynamicLLVM::LLVMGetParamTypes(llfuncType, funcParamTypes.data());

	// With opaque pointers an argument's LLVM type is just "ptr addrspace(n)",
	// so the real type of every non-buffer argument has to come from its AIR
	// descriptor rather than from funcParamTypes.
	auto airArgumentType = [&](LLVMValueRef parameterOperand) {
		auto typeNameNode = findAIMDValue(parameterOperand, "air.arg_type_name");
		if (!typeNameNode) {
			throw ImpossibleResultID("argument descriptor has no air.arg_type_name");
		}
		return spirvTypeForAIRTypeName(builder, _module.get(), llvmMDStringToStringView(typeNameNode));
	};

	auto isPositionOutput = [&](LLVMValueRef descriptor) {
		return isMarked(descriptor, "air.position");
	};
	auto isRasterVertex = [&]() {
		return funcInfo.type == FunctionType::Vertex || funcInfo.type == FunctionType::PostTessellationVertex;
	};
	auto descriptorKind = [](LLVMValueRef descriptor) -> std::string_view {
		std::vector<LLVMValueRef> info(DynamicLLVM::LLVMGetMDNodeNumOperands(descriptor));
		DynamicLLVM::LLVMGetMDNodeOperands(descriptor, info.data());
		return !info.empty() && info[0] && DynamicLLVM::LLVMIsAMDString(info[0])
			? llvmMDStringToStringView(info[0]) : std::string_view();
	};
	auto addMode = [&](SPIRV::ExecutionMode mode) {
		builder.addExecutionMode(entryFunction.id, { mode, false, {} });
	};
	auto builtinOutput = [&](SPIRV::ResultID type, SPIRV::BuiltinID builtin) {
		auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, type, 8));
		auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Output);
		builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(builtin) } });
		builder.referenceGlobalVariable(var);
		return var;
	};
	enum class OutputStoreKind { Ordinary, Position, PointSize, ClipDistance, SampleMask, Ignored };
	std::vector<OutputStoreKind> outputStoreKinds;
	std::vector<uint32_t> outputElementCounts;

	// the member of the return struct that is the point size, or SIZE_MAX
	size_t pointSizeOutputIndex = SIZE_MAX;

	// the varyings of this function, for pairing it with the other stage (see FunctionInfo::stageInterface)
	bool stageInterfacePositional = false;
	auto recordVarying = [&](LLVMValueRef descriptor, uint32_t location) {
		std::string name, type;
		if (!airGeneratedVarying(descriptor, name, type)) {
			stageInterfacePositional = true;
			return;
		}
		funcInfo.stageInterface.push_back({ name, type, location, false });
	};

	if (DynamicLLVM::LLVMGetTypeKind(funcRetType) == LLVMStructTypeKind) {
		// analyze return value and mark special values (like the position)
		uint32_t location = 0;
		for (size_t i = 0; i < returnValueOperands.size(); ++i) {
			auto& returnValueOperand = returnValueOperands[i];
			auto kind = descriptorKind(returnValueOperand);
			auto llvmType = DynamicLLVM::LLVMStructGetTypeAtIndex(funcRetType, i);
			auto type = llvmTypeToSPIRVType(builder, llvmType);
			if (funcInfo.type == FunctionType::Fragment && kind == "air.imageblock_data") {
				funcInfo.fragmentImageblock = true;
				_outputValueIDs.push_back(SPIRV::ResultIDInvalid);
				_outputStoreTypes.push_back(SPIRV::ResultIDInvalid);
				outputStoreKinds.push_back(OutputStoreKind::Ignored);
				outputElementCounts.push_back(1);
				continue;
			}

			if (isPositionOutput(returnValueOperand)) {
				if (!isRasterVertex() || type != vec4Type) {
					throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.position type");
				}
				_positionOutputIndex = i;
				_outputValueIDs.push_back(SPIRV::ResultIDInvalid);
				_outputStoreTypes.push_back(SPIRV::ResultIDInvalid);
				outputStoreKinds.push_back(OutputStoreKind::Position);
				outputElementCounts.push_back(1);
				continue;
			}

			// [[point_size]] is the PointSize built-in, not a varying: it takes no Location and pairs with no input
			if (funcInfo.type == FunctionType::Vertex && isMarked(returnValueOperand, "air.point_size")) {
				pointSizeOutputIndex = i;
				_outputValueIDs.push_back(SPIRV::ResultIDInvalid);
				_outputStoreTypes.push_back(SPIRV::ResultIDInvalid);
				outputStoreKinds.push_back(OutputStoreKind::PointSize);
				outputElementCounts.push_back(1);
				continue;
			}

			if (funcInfo.type == FunctionType::Vertex && kind == "air.clip_distance") {
				uint32_t count = 1;
				if (DynamicLLVM::LLVMGetTypeKind(llvmType) == LLVMArrayTypeKind) {
					count = DynamicLLVM::LLVMGetArrayLength(llvmType);
				}
				if (auto countNode = findAIMDValue(returnValueOperand, "air.clip_distance_array_size")) {
					if (!DynamicLLVM::LLVMIsAConstantInt(countNode)) {
						throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.clip_distance_array_size");
					}
					count = DynamicLLVM::LLVMConstIntGetZExtValue(countNode);
				}
				bool scalar = DynamicLLVM::LLVMGetTypeKind(llvmType) == LLVMFloatTypeKind;
				bool array = DynamicLLVM::LLVMGetTypeKind(llvmType) == LLVMArrayTypeKind
					&& DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMGetElementType(llvmType)) == LLVMFloatTypeKind
					&& DynamicLLVM::LLVMGetArrayLength(llvmType) == count;
				if (count < 1 || count > 8 || (!scalar && !array) || (scalar && count != 1)) {
					throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.clip_distance type or size");
				}
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, floatType, count, sizeof(float) * count, alignof(float));
				arrayType.layoutFree = true;
				auto interfaceType = builder.declareType(arrayType);
				auto var = builtinOutput(interfaceType, SPIRV::BuiltinID::ClipDistance);
				builder.requireCapability(SPIRV::Capability::ClipDistance);
				_outputValueIDs.push_back(var);
				_outputStoreTypes.push_back(interfaceType);
				outputStoreKinds.push_back(OutputStoreKind::ClipDistance);
				outputElementCounts.push_back(count);
				continue;
			}

			if (funcInfo.type == FunctionType::Vertex && (kind == "air.render_target_array_index" || kind == "air.viewport_array_index")) {
				auto typeNameNode = findAIMDValue(returnValueOperand, "air.arg_type_name");
				auto typeName = typeNameNode ? llvmMDStringToStringView(typeNameNode) : std::string_view();
				if (DynamicLLVM::LLVMGetTypeKind(llvmType) != LLVMIntegerTypeKind
					|| (DynamicLLVM::LLVMGetIntTypeWidth(llvmType) != 16 && DynamicLLVM::LLVMGetIntTypeWidth(llvmType) != 32)
					|| (typeName != "uint" && typeName != "ushort")) {
					throw ImpossibleResultID("output member " + std::to_string(i) + " of kind " + std::string(kind) + " has an invalid type");
				}
				auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
				bool layer = kind == "air.render_target_array_index";
				auto var = builtinOutput(u32Type, layer ? SPIRV::BuiltinID::Layer : SPIRV::BuiltinID::ViewportIndex);
				builder.requireCapability(layer ? SPIRV::Capability::ShaderLayer : SPIRV::Capability::ShaderViewportIndex);
				_outputValueIDs.push_back(var);
				_outputStoreTypes.push_back(u32Type);
				outputStoreKinds.push_back(OutputStoreKind::Ordinary);
				outputElementCounts.push_back(1);
				continue;
			}

			if (funcInfo.type == FunctionType::Fragment && kind == "air.depth") {
				if (type != floatType) {
					throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.depth type");
				}
				auto qualifierNode = findAIMDValue(returnValueOperand, "air.depth_qualifier");
				auto qualifier = qualifierNode && DynamicLLVM::LLVMIsAMDString(qualifierNode)
					? llvmMDStringToStringView(qualifierNode) : std::string_view();
				if (qualifier != "air.any" && qualifier != "air.less" && qualifier != "air.greater") {
					throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.depth_qualifier");
				}
				auto var = builtinOutput(floatType, SPIRV::BuiltinID::FragDepth);
				addMode(SPIRV::ExecutionMode::DepthReplacing);
				if (qualifier == "air.less") addMode(SPIRV::ExecutionMode::DepthLess);
				if (qualifier == "air.greater") addMode(SPIRV::ExecutionMode::DepthGreater);
				_outputValueIDs.push_back(var);
				_outputStoreTypes.push_back(SPIRV::ResultIDInvalid);
				outputStoreKinds.push_back(OutputStoreKind::Ordinary);
				outputElementCounts.push_back(1);
				continue;
			}

			if (funcInfo.type == FunctionType::Fragment && kind == "air.stencil") {
				if (DynamicLLVM::LLVMGetTypeKind(llvmType) != LLVMIntegerTypeKind || DynamicLLVM::LLVMGetIntTypeWidth(llvmType) != 32) {
					throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.stencil type");
				}
				auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
				auto var = builtinOutput(u32Type, SPIRV::BuiltinID::FragStencilRefEXT);
				builder.requireCapability(SPIRV::Capability::StencilExportEXT);
				builder.requireExtension("SPV_EXT_shader_stencil_export");
				addMode(SPIRV::ExecutionMode::StencilRefReplacingEXT);
				_outputValueIDs.push_back(var);
				_outputStoreTypes.push_back(u32Type);
				outputStoreKinds.push_back(OutputStoreKind::Ordinary);
				outputElementCounts.push_back(1);
				continue;
			}

			if (funcInfo.type == FunctionType::Fragment && kind == "air.sample_mask") {
				if (DynamicLLVM::LLVMGetTypeKind(llvmType) != LLVMIntegerTypeKind || DynamicLLVM::LLVMGetIntTypeWidth(llvmType) != 32) {
					throw ImpossibleResultID("output member " + std::to_string(i) + " has an invalid air.sample_mask type");
				}
				auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, u32Type, 1, sizeof(uint32_t), alignof(uint32_t));
				arrayType.layoutFree = true;
				auto var = builtinOutput(builder.declareType(arrayType), SPIRV::BuiltinID::SampleMask);
				_outputValueIDs.push_back(var);
				_outputStoreTypes.push_back(u32Type);
				outputStoreKinds.push_back(OutputStoreKind::SampleMask);
				outputElementCounts.push_back(1);
				continue;
			}

			bool ordinary = (isRasterVertex() && kind == "air.vertex_output")
				|| (funcInfo.type == FunctionType::Fragment && kind == "air.render_target");
			if (!ordinary && kind.substr(0, 4) == "air.") {
				throw ImpossibleResultID("output member " + std::to_string(i) + " of kind " + std::string(kind) + " is not supported");
			}
			auto storeType = widenedInterfaceType(builder, type);
			if (storeType != SPIRV::ResultIDInvalid && funcInfo.type == FunctionType::Fragment) {
				storeType = signedForDescriptor(builder, storeType, returnValueOperand);
			}
			if (storeType != SPIRV::ResultIDInvalid) type = storeType;
			auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, type, 8));
			auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Output);
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Location, { airInterfaceLocation(returnValueOperand, location) } });
			if (isRasterVertex()) recordVarying(returnValueOperand, airInterfaceLocation(returnValueOperand, location));
			++location;
			_outputValueIDs.push_back(var);
			_outputStoreTypes.push_back(storeType);
			outputStoreKinds.push_back(OutputStoreKind::Ordinary);
			outputElementCounts.push_back(1);
			builder.referenceGlobalVariable(var);
		}
	} else if (DynamicLLVM::LLVMGetTypeKind(funcRetType) != LLVMVoidTypeKind) {
		auto type = llvmTypeToSPIRVType(builder, funcRetType);
		if (!returnValueOperands.empty() && isPositionOutput(returnValueOperands[0])) {
			if (!isRasterVertex() || type != vec4Type) {
				throw ImpossibleResultID("unsupported single position output type");
			}
			_positionOutputIndex = 0;
			_outputValueIDs.push_back(SPIRV::ResultIDInvalid);
			_outputStoreTypes.push_back(SPIRV::ResultIDInvalid);
			outputStoreKinds.push_back(OutputStoreKind::Position);
			outputElementCounts.push_back(1);
		} else {
			auto kind = returnValueOperands.empty() ? std::string_view() : descriptorKind(returnValueOperands[0]);
			if (!returnValueOperands.empty() && kind.substr(0, 4) == "air."
				&& ((isRasterVertex() && kind != "air.vertex_output")
					|| (funcInfo.type == FunctionType::Fragment && kind != "air.render_target"))) {
				throw ImpossibleResultID("output of kind " + std::string(kind) + " is not supported");
			}
			auto storeType = widenedInterfaceType(builder, type);
			if (storeType != SPIRV::ResultIDInvalid && funcInfo.type == FunctionType::Fragment && !returnValueOperands.empty()) {
				storeType = signedForDescriptor(builder, storeType, returnValueOperands[0]);
			}
			if (storeType != SPIRV::ResultIDInvalid) {
				type = storeType;
			}
			auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, type, 8));
			auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Output);
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Location, { returnValueOperands.empty() ? 0 : airInterfaceLocation(returnValueOperands[0], 0) } });
			if (!returnValueOperands.empty() && isRasterVertex()) {
				recordVarying(returnValueOperands[0], airInterfaceLocation(returnValueOperands[0], 0));
			}
			_outputValueIDs.push_back(var);
			_outputStoreTypes.push_back(storeType);
			outputStoreKinds.push_back(OutputStoreKind::Ordinary);
			outputElementCounts.push_back(1);
			builder.referenceGlobalVariable(var);
		}
	}

	// the resources bound at program scope follow the declared parameters
	parameterOperands.insert(parameterOperands.end(), _programScopeBindings.begin(), _programScopeBindings.end());
	if (postTessellationVertex) {
		for (auto parameter: parameterOperands) {
			auto info = airParameterOperands(parameter);
			auto kind = airParameterKind(info);
			auto includeLocation = [&](LLVMValueRef descriptor) {
				auto location = findAIMDValue(descriptor, "air.location_index");
				if (location && DynamicLLVM::LLVMIsAConstantInt(location)) {
					nextPatchBuiltinLocation = std::max(nextPatchBuiltinLocation,
						static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(location) + 1));
				}
			};
			if (kind == "air.patch_input") {
				includeLocation(parameter);
			} else if (kind == "air.patch_control_point_input") {
				for (size_t i = 2; i < info.size(); ++i) {
					if (info[i] && DynamicLLVM::LLVMGetValueKind(info[i]) == LLVMMetadataAsValueValueKind
						&& !DynamicLLVM::LLVMIsAMDString(info[i])) {
						includeLocation(info[i]);
					}
				}
			}
		}
	}

	auto isThreadgroupArgument = [&](size_t parameter) {
		return std::any_of(_threadgroupArguments.begin(), _threadgroupArguments.end(), [&](const auto& argument) { return argument.parameter == parameter; });
	};

	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		if (auto argument = airArgumentInfo(parameterOperands[i])) {
			argument->threadgroupMemory = isThreadgroupArgument(i);
			funcInfo.arguments.push_back(std::move(*argument));
		}
		if (auto argumentBuffer = airArgumentBufferInfo(parameterOperands[i])) {
			funcInfo.argumentBuffers.push_back(std::move(*argumentBuffer));
		}
	}

	// threadgroup memory arguments: arrays whose length is a specialization constant (see lowerThreadgroupArguments)
	for (const auto& argument: _threadgroupArguments) {
		if (std::any_of(funcInfo.threadgroupArguments.begin(), funcInfo.threadgroupArguments.end(), [&](const auto& other) { return other.index == argument.index; })) {
			throw ImpossibleResultID("two threadgroup memory arguments with index " + std::to_string(argument.index));
		}
		uint32_t specializationID = firstThreadgroupArgumentSpecializationID + static_cast<uint32_t>(argument.index);
		SPIRV::ResultID pointerType;
		{
			LayoutFreeScope layoutFree(true);
			auto elementType = llvmTypeToSPIRVType(builder, argument.elementType);
			auto element = *builder.reverseLookupType(elementType);
			size_t count = StorageAsWords::threadgroupMemoryBound / argument.elementSize + 1;
			SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, elementType, count, argument.elementSize * count, element.alignment);
			arrayType.layoutFree = true;
			arrayType.arrayLengthSpecializationID = specializationID;
			pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Workgroup, builder.declareType(arrayType), 8));
		}
		auto variable = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::Workgroup);
		builder.setResultType(variable, pointerType);
		builder.associateExistingResultID(variable, reinterpret_cast<uintptr_t>(argument.global));
		builder.referenceGlobalVariable(variable);
		funcInfo.threadgroupArguments.push_back({ argument.index, specializationID, argument.elementSize });
	}

	if (_imageblock.global) {
		LayoutFreeScope layoutFree(true);
		auto wordType = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, true));
		SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, wordType,
			StorageAsWords::threadgroupMemoryBound / 4, StorageAsWords::threadgroupMemoryBound, 4);
		arrayType.layoutFree = true;
		arrayType.arrayLengthSpecializationID = imageblockWordCountSpecializationID;
		auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Workgroup,
			builder.declareType(arrayType), 8));
		auto variable = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::Workgroup);
		builder.setResultType(variable, pointerType);
		builder.associateExistingResultID(variable, reinterpret_cast<uintptr_t>(_imageblock.global));
		builder.referenceGlobalVariable(variable);
	}

	//
	// function constants
	//
	// Each constant becomes a specialization constant, with a second boolean one telling whether the
	// application gave it a value. The module's static initializer, which copies the constants into the
	// globals the function reads and derives the constants built from them, is translated as a prefix of
	// the function (see `initializerInstructions`), so reads of those globals see ordinary values.
	std::unordered_map<LLVMValueRef, SPIRV::ResultID> functionConstantDefined;
	std::unordered_map<LLVMValueRef, size_t> functionConstantInfoIndex;
	// the instructions of the module's static initializer (everything before its return), which only
	// exists when the module has function constants
	std::vector<LLVMValueRef> initializerInstructions;
	for (auto function = DynamicLLVM::LLVMGetFirstFunction(_module.get()); function; function = DynamicLLVM::LLVMGetNextFunction(function)) {
		auto section = DynamicLLVM::LLVMGetSection(function);
		if (!section || std::string_view(section) != "air.static_init") {
			continue;
		}
		auto block = DynamicLLVM::LLVMGetFirstBasicBlock(function);
		if (!block || DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			throw ImpossibleResultID("the static initializer does not consist of one basic block");
		}
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) == LLVMRet) {
				break;
			}
			initializerInstructions.push_back(inst);
		}
	}
	{
		auto constantCount = DynamicLLVM::LLVMGetNamedMetadataNumOperands(_module.get(), "air.function_constants");
		std::vector<LLVMValueRef> constantEntries(constantCount);
		DynamicLLVM::LLVMGetNamedMetadataOperands(_module.get(), "air.function_constants", constantEntries.data());
		for (auto entry: constantEntries) {
			std::vector<LLVMValueRef> fields(DynamicLLVM::LLVMGetMDNodeNumOperands(entry));
			DynamicLLVM::LLVMGetMDNodeOperands(entry, fields.data());
			if (fields.size() < 4 || !DynamicLLVM::LLVMIsAMDString(fields[1]) || !DynamicLLVM::LLVMIsAMDString(fields[2]) || !DynamicLLVM::LLVMIsAConstantInt(fields[3])) {
				throw ImpossibleResultID("malformed air.function_constants entry");
			}

			FunctionConstantInfo info;
			auto typeName = llvmMDStringToStringView(fields[1]);
			info.name = std::string(llvmMDStringToStringView(fields[2]));
			info.index = DynamicLLVM::LLVMConstIntGetZExtValue(fields[3]);
			if (info.index > maxFunctionConstantIndex) {
				throw ImpossibleResultID("function constant index out of range");
			}
			info.specializationID = firstFunctionConstantSpecializationID + info.index;
			info.definedSpecializationID = firstFunctionConstantSpecializationID + maxFunctionConstantIndex + 1 + info.index;

			auto global = fields[0];
			auto storageType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGlobalGetValueType(global));
			// a vector constant (float2, ushort4, ...) has a specialization constant per component: the first has
			// specializationID, the others the SpecIds from firstConstantComponentSpecializationID on (see there)
			std::string_view baseName;
			size_t componentCount = 1;
			if (!splitMetalTypeName(typeName, baseName, componentCount) || typeName.substr(0, 7) == "packed_") {
				throw ImpossibleResultID("unsupported function constant type " + std::string(typeName));
			}
			auto storage = *builder.reverseLookupType(storageType);
			if ((componentCount == 1) != (storage.backingType != SPIRV::Type::BackingType::Vector) || (componentCount > 1 && storage.entryCount != componentCount)) {
				throw ImpossibleResultID("function constant " + info.name + " of type " + std::string(typeName) + " is stored in a global of another shape");
			}
			auto storageComponentType = componentCount == 1 ? storageType : storage.targetType;
			std::vector<SPIRV::ResultID> components;
			for (size_t component = 0; component < componentCount; ++component) {
				uint32_t specializationID = info.specializationID;
				if (component > 0) {
					specializationID = firstConstantComponentSpecializationID + 3 * info.index + (component - 1);
					info.componentSpecializationIDs.push_back(specializationID);
				}
				SPIRV::ResultID value = SPIRV::ResultIDInvalid;
				if (baseName == "bool") {
					info.type = FunctionConstantInfo::Type::Bool;
					value = builder.declareConstantScalar<bool>(false, specializationID);
					// LLVM keeps a bool in a byte
					if (builder.reverseLookupType(storageComponentType)->backingType == SPIRV::Type::BackingType::Integer) {
						value = builder.encodeOp(SPIRV::Opcode::Select, storageComponentType, { value, integerConstantOfType(builder, storageComponentType, 1), integerConstantOfType(builder, storageComponentType, 0) });
					}
				} else if (baseName == "short" || baseName == "ushort") {
					info.type = baseName == "short" ? FunctionConstantInfo::Type::Short : FunctionConstantInfo::Type::UShort;
					// LLVM represents both 16-bit integers with the same storage type.
					value = builder.declareConstantScalar<int16_t>(0, specializationID);
				} else if (baseName == "int" || baseName == "uint") {
					// the 32 bits are the same whichever way they are read, and LLVM has no unsigned integers
					info.type = baseName == "int" ? FunctionConstantInfo::Type::Int : FunctionConstantInfo::Type::UInt;
					value = builder.declareConstantScalar<int32_t>(0, specializationID);
				} else if (baseName == "float") {
					info.type = FunctionConstantInfo::Type::Float;
					value = builder.declareConstantScalar<float>(0, specializationID);
				} else if (baseName == "half") {
					// a 16-bit float specialization constant, which Vulkan sets from 2 bytes
					info.type = FunctionConstantInfo::Type::Half;
					Iridium::Float16 zero = 0.0;
					value = builder.declareConstantScalar<const Iridium::Float16*>(&zero, specializationID);
				} else {
					throw ImpossibleResultID("unsupported function constant type " + std::string(typeName));
				}
				components.push_back(value);
			}

			auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Private, storageType, 8));
			auto variable = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::Private);
			builder.setResultType(variable, pointerType);
			builder.associateExistingResultID(variable, reinterpret_cast<uintptr_t>(global));
			functionConstantDefined[global] = builder.declareConstantScalar<bool>(false, info.definedSpecializationID);

			auto value = componentCount == 1 ? components[0] : builder.encodeOp(SPIRV::Opcode::CompositeConstruct, storageType, components);
			builder.encodeStore(variable, value);

			functionConstantInfoIndex[global] = funcInfo.functionConstants.size();
			funcInfo.functionConstants.push_back(std::move(info));
		}
	}

	//
	// analyze parameters and mark special values (like the vertex ID)
	//

	// first, count how many buffers we have (we'll need this later)
	uint32_t bufferCount = 0;
	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		auto& parameterOperand = parameterOperands[i];

		// info[0] is the parameter index
		// info[1] is the kind
		// everything after that depends on the kind
		auto parameterInfo = airParameterOperands(parameterOperand);

		auto kind = airParameterKind(parameterInfo);

		// An argument buffer (air.indirect_buffer) is passed like any other buffer, by its address: the function
		// reads its members from memory. Constants are inline, a pointer member is an address, and a texture or
		// sampler member holds the resource's ID, which names it in the resource heap (see heapTexturePointer).
		if (isBufferBindingKind(kind) && !isThreadgroupArgument(i)) {
			++bufferCount;
		}
	}

	std::vector<SPIRV::Type::Member> bufferMembers;
	if (bufferCount > 0) {
		// if we have buffers, add a global variable for the UBO that contains their physical addresses

		uint32_t bufferIndex = 0;
		for (size_t i = 0; i < parameterOperands.size(); ++i) {
			auto& parameterOperand = parameterOperands[i];

			// info[0] is the parameter index
			// info[1] is the kind
			// everything after that depends on the kind
			auto parameterInfo = airParameterOperands(parameterOperand);

			auto kind = airParameterKind(parameterInfo);

			if (isBufferBindingKind(kind) && !isThreadgroupArgument(i)) {
				auto typeNameNode = findAIMDValue(parameterOperand, "air.arg_type_name");
				if (!typeNameNode) {
					throw ImpossibleResultID(std::string(kind) + " descriptor has no air.arg_type_name");
				}
				auto typeName = llvmMDStringToStringView(typeNameNode);
				std::string_view base;
				size_t count = 0;
				if (typeName.substr(0, 7) == "packed_" && splitMetalTypeName(typeName, base, count) && count == 3) {
					if (auto scalar = spirvScalarTypeForMetalBase(base)) {
						_packed3Buffers.emplace(DynamicLLVM::LLVMGetParam(_function, i), "argument " + std::to_string(i) + " declared " +
							std::string(typeName) + " (" + std::to_string(3 * scalar->size) + "-byte elements)");
					}
				}
				// The decoration keeps this block type distinct from an AIR structure with the same pointer members.
				bufferMembers.push_back(SPIRV::Type::Member { physicalPointerType(builder), 8 * bufferIndex,
					{ SPIRV::Decoration { SPIRV::DecorationType::NonWritable, {} } } });
				++bufferIndex;
			}
		}

		auto structType = builder.declareType(SPIRV::Type(SPIRV::Type::StructureTag {}, bufferMembers, bufferIndex * 8, 8));
		auto structPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Uniform, structType, 8));

		builder.addDecoration(structType, SPIRV::Decoration { SPIRV::DecorationType::Block, {} });

		uboPointersVar = builder.addGlobalVariable(structPtrType, SPIRV::StorageClass::Uniform);
		builder.referenceGlobalVariable(uboPointersVar);

		builder.addDecoration(uboPointersVar, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { funcInfo.type == FunctionType::Fragment ? 1u : 0u } });
		builder.addDecoration(uboPointersVar, SPIRV::Decoration { SPIRV::DecorationType::Binding, { 0 } });
	}

	uint32_t paramLocation = 0;
	uint32_t bufferIndex = 0;

	// internal binding indices are the actual bindings we expect Indium to bind resources with.
	//
	// as required by Indium, we must assign indices in the following order:
	//   1. buffers (really only 1 index for all buffers)
	//   2. stage-ins
	//   3. textures
	//   4. samplers
	size_t internalBindingIndex = 0;
	struct TileImage {
		SPIRV::ResultID variable = SPIRV::ResultIDInvalid;
		SPIRV::ResultID imageType = SPIRV::ResultIDInvalid;
		SPIRV::ResultID texelType = SPIRV::ResultIDInvalid;
		std::string typeName;
	};
	std::unordered_map<size_t, TileImage> tileImages;
	std::map<std::pair<SPIRV::ResultID, bool>, SPIRV::FunctionInfo> tileImageAccess;
	auto tileCoordinateType = _implicitImageblockDescription
		? builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 2, u32Type)) : SPIRV::ResultIDInvalid;

	if (bufferCount > 0) {
		// we put all our buffer addresses into a single UBO which occupies a single internal binding
		++internalBindingIndex;
	}

	SPIRV::ResultID pushConstants = SPIRV::ResultIDInvalid;
	SPIRV::ResultID stageInRegionPointerType = SPIRV::ResultIDInvalid;
	constexpr uint32_t textureMaskSize = 16;
	const uint32_t textureMaskOffset = funcInfo.type == FunctionType::Fragment ? 2 * textureMaskSize
		: funcInfo.type == FunctionType::Object ? 4 * textureMaskSize
		: funcInfo.type == FunctionType::Mesh ? 6 * textureMaskSize : 0;
	auto pushConstantBlock = [&] {
		if (pushConstants != SPIRV::ResultIDInvalid) return pushConstants;
		const std::unordered_set<SPIRV::Decoration> readOnly { SPIRV::Decoration { SPIRV::DecorationType::NonWritable, {} } };
		auto maskType = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 4,
			builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false))));
		// Share the block between texture flags and the compute region address.
		std::vector<SPIRV::Type::Member> members {
			{ maskType, textureMaskOffset, readOnly },
			{ maskType, textureMaskOffset + textureMaskSize, readOnly },
		};
		uint32_t end = textureMaskOffset + 2 * textureMaskSize;
		if (funcInfo.readsStageInRegion) {
			auto wordType = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
			std::vector<SPIRV::Type::Member> words;
			for (uint32_t i = 0; i < 6; ++i) words.push_back({ wordType, i * 4, {} });
			auto regionType = builder.declareType(SPIRV::Type(SPIRV::Type::StructureTag {}, words, 24, 4));
			stageInRegionPointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::PhysicalStorageBuffer, regionType, 8));
			members.push_back({ stageInRegionPointerType, FunctionInfo::stageInRegionAddressOffset, readOnly });
			end = FunctionInfo::stageInRegionAddressOffset + 8;
		}
		auto blockType = builder.declareType(SPIRV::Type(SPIRV::Type::StructureTag {}, members, end, textureMaskSize));
		builder.addDecoration(blockType, SPIRV::Decoration { SPIRV::DecorationType::Block, {} });
		auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::PushConstant, blockType, 8));
		pushConstants = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::PushConstant);
		builder.setResultType(pushConstants, pointerType);
		builder.referenceGlobalVariable(pushConstants);
		return pushConstants;
	};

	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		auto& parameterOperand = parameterOperands[i];

		// info[0] is the parameter index
		// info[1] is the kind
		// everything after that depends on the kind
		auto parameterInfo = airParameterOperands(parameterOperand);

		auto kind = airParameterKind(parameterInfo);
		auto llparam = DynamicLLVM::LLVMGetParam(_function, i);
		auto llparamVal = reinterpret_cast<uintptr_t>(llparam);

		if (isThreadgroupArgument(i)) {
			// nothing uses the parameter itself any more
			_parameterIDs.push_back(SPIRV::ResultIDInvalid);
		} else if (kind == "air.patch_control_point_input") {
			if (!postTessellationVertex || funcInfo.patchControlPointCount == 0) {
				throw ImpossibleResultID("patch control-point input has no declared control-point count");
			}
			// AIR exposes a patch_control_point<T> through a metadata-described intrinsic instead of an
			// ordinary parameter value, as shown by the tess fixture.
			for (size_t member = 2; member < parameterInfo.size(); ++member) {
				auto descriptor = parameterInfo[member];
				auto locationNode = descriptor ? findAIMDValue(descriptor, "air.location_index") : nullptr;
				if (!locationNode) {
					continue;
				}
				if (!DynamicLLVM::LLVMIsAConstantInt(locationNode)) {
					throw ImpossibleResultID("patch control-point member has a non-integer location");
				}
				auto valueType = airArgumentType(descriptor);
				auto interfaceType = widenedInterfaceType(builder, valueType);
				if (interfaceType == SPIRV::ResultIDInvalid) interfaceType = valueType;
				auto element = *builder.reverseLookupType(interfaceType);
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, interfaceType, 32, element.size * 32, element.alignment);
				arrayType.layoutFree = true;
				auto array = builder.declareType(arrayType);
				auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, array, 8));
				auto variable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Input);
				builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Location,
					{ static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(locationNode)) } });
				builder.referenceGlobalVariable(variable);
				patchControlPointInputs.push_back({ valueType, interfaceType, variable });
			}
			if (patchControlPointInputs.empty()) {
				throw ImpossibleResultID("patch control-point input has no members");
			}
			_parameterIDs.push_back(SPIRV::ResultIDInvalid);
		} else if (kind == "air.patch_input") {
			if (!postTessellationVertex) {
				throw ImpossibleResultID("patch input is not part of a post-tessellation vertex function");
			}
			auto locationNode = findAIMDValue(parameterOperand, "air.location_index");
			if (!locationNode || !DynamicLLVM::LLVMIsAConstantInt(locationNode)) {
				throw ImpossibleResultID("patch input has no integer location");
			}
			auto type = airArgumentType(parameterOperand);
			auto interfaceType = widenedInterfaceType(builder, type);
			if (interfaceType == SPIRV::ResultIDInvalid) interfaceType = type;
			auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, interfaceType, 8));
			auto variable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Input);
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Patch });
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Location,
				{ static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(locationNode)) } });
			builder.referenceGlobalVariable(variable);
			auto value = builder.encodeLoad(interfaceType, variable);
			if (interfaceType != type) value = convertInterfaceValue(builder, type, value);
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (kind == "air.position_in_patch") {
			if (!postTessellationVertex) {
				throw ImpossibleResultID("position_in_patch is not part of a post-tessellation vertex function");
			}
			auto type = airArgumentType(parameterOperand);
			auto typeInfo = builder.reverseLookupType(type);
			size_t expected = funcInfo.patchTopology == PatchTopology::Triangle ? 3 : 2;
			if (!typeInfo || typeInfo->backingType != SPIRV::Type::BackingType::Vector || typeInfo->entryCount != expected
				|| builder.reverseLookupType(typeInfo->targetType)->backingType != SPIRV::Type::BackingType::FloatingPoint
				|| builder.reverseLookupType(typeInfo->targetType)->scalarWidth != 32) {
				throw ImpossibleResultID("position_in_patch has the wrong type for the patch topology");
			}
			auto vec3 = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 3, floatType));
			auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, vec3, 8));
			auto variable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Input);
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Builtin,
				{ static_cast<uint32_t>(SPIRV::BuiltinID::TessCoord) } });
			builder.referenceGlobalVariable(variable);
			auto value = builder.encodeLoad(vec3, variable);
			if (expected == 2) value = builder.encodeVectorShuffle(type, value, value, { 0, 1 });
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (kind == "air.patch_id") {
			if (!postTessellationVertex) {
				throw ImpossibleResultID("patch_id is not part of a post-tessellation vertex function");
			}
			auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(llparam));
			auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, u32Type, 8));
			auto variable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Input);
			uint32_t location = nextPatchBuiltinLocation++;
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Patch });
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Location, { location } });
			builder.referenceGlobalVariable(variable);
			auto value = asParameterType(builder.encodeLoad(u32Type, variable), type);
			funcInfo.patchIDPatchLocation = location;
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (kind == "air.mesh" || kind == "air.mesh_grid_properties") {
			// These opaque handles are consumed by mesh AIR intrinsics, not by ordinary pointer operations.
			_parameterIDs.push_back(SPIRV::ResultIDInvalid);
		} else if (kind == "air.payload") {
			if (funcInfo.type != FunctionType::Object && funcInfo.type != FunctionType::Mesh) {
				throw ImpossibleResultID("air.payload is not an object or mesh argument");
			}
			if (taskPayloadVariable != SPIRV::ResultIDInvalid) {
				throw ImpossibleResultID("an object or mesh function has more than one payload");
			}
			LayoutFreeScope layoutFree(true);
			auto parameterType = funcParamTypes[i];
			if (DynamicLLVM::LLVMGetTypeKind(parameterType) != LLVMPointerTypeKind) {
				throw ImpossibleResultID("air.payload is not a pointer");
			}
			LLVMTypeRef payloadLLVMType = declaredElementType(_module.get(), parameterOperand);
			for (auto use = DynamicLLVM::LLVMGetFirstUse(llparam); !payloadLLVMType && use; use = DynamicLLVM::LLVMGetNextUse(use)) {
				auto user = DynamicLLVM::LLVMGetUser(use);
				if (DynamicLLVM::LLVMGetValueKind(user) == LLVMInstructionValueKind
					&& DynamicLLVM::LLVMGetInstructionOpcode(user) == LLVMGetElementPtr) {
					payloadLLVMType = DynamicLLVM::LLVMGetGEPSourceElementType(user);
					break;
				}
			}
			if (!payloadLLVMType) throw ImpossibleResultID("air.payload has no recoverable pointee type");
			auto payloadType = llvmTypeToSPIRVType(builder, payloadLLVMType, true);
			auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::TaskPayloadWorkgroupEXT, payloadType, 8));
			taskPayloadVariable = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::TaskPayloadWorkgroupEXT);
			builder.referenceGlobalVariable(taskPayloadVariable);
			_parameterIDs.push_back(taskPayloadVariable);
			builder.associateExistingResultID(taskPayloadVariable, llparamVal);
			builder.setResultType(taskPayloadVariable, pointerType);
			if (auto size = findAIMDValue(parameterOperand, "air.arg_type_size"); size && DynamicLLVM::LLVMIsAConstantInt(size)) {
				funcInfo.payloadMemoryLength = DynamicLLVM::LLVMConstIntGetZExtValue(size);
			}
			if (auto alignment = findAIMDValue(parameterOperand, "air.arg_type_align_size"); alignment && DynamicLLVM::LLVMIsAConstantInt(alignment)) {
				funcInfo.payloadMemoryAlignment = DynamicLLVM::LLVMConstIntGetZExtValue(alignment);
			}
		} else if (kind == "air.vertex_id") {
			_vertexIDInputIndex = i;
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			if (DynamicLLVM::LLVMGetTypeKind(parameterType) != LLVMIntegerTypeKind ||
				(DynamicLLVM::LLVMGetIntTypeWidth(parameterType) != 16 && DynamicLLVM::LLVMGetIntTypeWidth(parameterType) != 32)) {
				throw ImpossibleResultID("vertex_id must be a 16-bit or 32-bit integer");
			}
			auto type = llvmTypeToSPIRVType(builder, parameterType);
			auto load = builder.encodeLoad(intType, vertexIndexVar);
			auto value = DynamicLLVM::LLVMGetIntTypeWidth(parameterType) == 16
				? builder.encodeUConvert(type, load) : builder.encodeBitcast(type, load);
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (kind == "air.base_vertex" || kind == "air.base_instance") {
			if (postTessellationVertex && kind == "air.base_instance") {
				auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
				auto type = llvmTypeToSPIRVType(builder, parameterType);
				auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, u32Type, 8));
				auto variable = builder.addGlobalVariable(pointer, SPIRV::StorageClass::Input);
				uint32_t location = nextPatchBuiltinLocation++;
				builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Patch });
				builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Location, { location } });
				builder.referenceGlobalVariable(variable);
				auto value = asParameterType(builder.encodeLoad(u32Type, variable), type);
				funcInfo.baseInstancePatchLocation = location;
				_parameterIDs.push_back(value);
				builder.associateExistingResultID(value, llparamVal);
				builder.setResultType(value, type);
				continue;
			}
			if (funcInfo.type != FunctionType::Vertex) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " of kind " + std::string(kind) + " is not a vertex input");
			}
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			auto typeNameNode = findAIMDValue(parameterOperand, "air.arg_type_name");
			auto typeName = typeNameNode ? llvmMDStringToStringView(typeNameNode) : std::string_view();
			if (DynamicLLVM::LLVMGetTypeKind(parameterType) != LLVMIntegerTypeKind
				|| (DynamicLLVM::LLVMGetIntTypeWidth(parameterType) != 16 && DynamicLLVM::LLVMGetIntTypeWidth(parameterType) != 32)
				|| (typeName != "uint" && typeName != "ushort")) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " of kind " + std::string(kind) + " must be uint or ushort");
			}
			auto builtin = kind == "air.base_vertex" ? SPIRV::BuiltinID::BaseVertex : SPIRV::BuiltinID::BaseInstance;
			auto type = llvmTypeToSPIRVType(builder, parameterType);
			auto value = asParameterType(stageIntegerInput(builtin, SPIRV::Capability::DrawParameters, false), type);
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (isBufferBindingKind(kind)) {
			// find the location index info
			size_t infoIdx = 0;
			for (; infoIdx < parameterInfo.size(); ++infoIdx) {
				if (parameterInfo[infoIdx] && DynamicLLVM::LLVMIsAMDString(parameterInfo[infoIdx])) {
					auto str = llvmMDStringToStringView(parameterInfo[infoIdx]);

					if (str == "air.location_index") {
						break;
					}
				}
			}

			if (infoIdx >= parameterInfo.size()) {
				// a vertex attribute is identified by its location, there is nothing to fall back on
				throw ImpossibleResultID("air.vertex_input descriptor has no air.location_index");
			}

			uint32_t bindingIndex = airParameterInteger(parameterInfo, infoIdx + 1);

			funcInfo.bindings.push_back(BindingInfo { BindingType::Buffer, bindingIndex, 0 });

			auto ptrType = bufferMembers[bufferIndex].id;
			auto ptrPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Uniform, ptrType, 8));
			auto access = builder.encodeAccessChain(ptrPtrType, uboPointersVar, { builder.declareConstantScalar<int32_t>(bufferIndex) });
			auto load = builder.encodeLoad(ptrType, access);

			_parameterIDs.push_back(load);

			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, ptrType);

			++bufferIndex;
		} else if (kind == "air.instance_id") {
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			if (DynamicLLVM::LLVMGetTypeKind(parameterType) != LLVMIntegerTypeKind
				|| (DynamicLLVM::LLVMGetIntTypeWidth(parameterType) != 16 && DynamicLLVM::LLVMGetIntTypeWidth(parameterType) != 32)) {
				throw ImpossibleResultID("instance_id must be a 16-bit or 32-bit integer");
			}
			auto var = builder.addGlobalVariable(ptrIntType, SPIRV::StorageClass::Input);
			if (postTessellationVertex) {
				uint32_t location = nextPatchBuiltinLocation++;
				builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Patch });
				builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Location, { location } });
				funcInfo.instanceIDPatchLocation = location;
			} else {
				builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::InstanceIndex) } });
			}
			builder.referenceGlobalVariable(var);
			// the parameter may be a ushort, while InstanceIndex has 32 bits
			auto type = llvmTypeToSPIRVType(builder, parameterType);
			auto value = asParameterType(builder.encodeLoad(intType, var), type);
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (kind == "air.primitive_id" || kind == "air.sample_id" || kind == "air.sample_mask_in"
			|| kind == "air.render_target_array_index" || kind == "air.viewport_array_index") {
			if (funcInfo.type != FunctionType::Fragment) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " of kind " + std::string(kind) + " is not a fragment input");
			}
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			auto width = DynamicLLVM::LLVMGetTypeKind(parameterType) == LLVMIntegerTypeKind
				? DynamicLLVM::LLVMGetIntTypeWidth(parameterType) : 0;
			auto typeNameNode = findAIMDValue(parameterOperand, "air.arg_type_name");
			auto typeName = typeNameNode ? llvmMDStringToStringView(typeNameNode) : std::string_view();
			bool layer = kind == "air.render_target_array_index";
			bool viewport = kind == "air.viewport_array_index";
			bool narrowAllowed = layer || viewport;
			if ((width != 32 && (!narrowAllowed || width != 16)) || (typeName != "uint" && (!narrowAllowed || typeName != "ushort"))) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " of kind " + std::string(kind) + " has an invalid type");
			}
			SPIRV::BuiltinID builtin = SPIRV::BuiltinID::PrimitiveId;
			std::optional<SPIRV::Capability> capability = SPIRV::Capability::Geometry;
			bool arrayOfOne = false;
			if (kind == "air.sample_id") {
				builtin = SPIRV::BuiltinID::SampleId;
				capability = SPIRV::Capability::SampleRateShading;
			} else if (kind == "air.sample_mask_in") {
				builtin = SPIRV::BuiltinID::SampleMask;
				capability.reset();
				arrayOfOne = true;
				if (hasAIMDFlag(parameterOperand, "air.post_depth_coverage")) {
					builder.requireCapability(SPIRV::Capability::SampleMaskPostDepthCoverage);
					builder.requireExtension("SPV_KHR_post_depth_coverage");
					addMode(SPIRV::ExecutionMode::PostDepthCoverage);
				}
			} else if (layer) {
				builtin = SPIRV::BuiltinID::Layer;
				capability = SPIRV::Capability::ShaderLayer;
			} else if (viewport) {
				builtin = SPIRV::BuiltinID::ViewportIndex;
				capability = SPIRV::Capability::ShaderViewportIndex;
			}
			auto type = llvmTypeToSPIRVType(builder, parameterType);
			auto value = asParameterType(stageIntegerInput(builtin, capability, arrayOfOne), type);
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, type);
		} else if (kind == "air.front_facing") {
			auto boolType = builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {}));
			auto boolPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, boolType, 8));
			auto var = builder.addGlobalVariable(boolPtrType, SPIRV::StorageClass::Input);
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::FrontFacing) } });
			builder.referenceGlobalVariable(var);
			auto load = builder.encodeLoad(boolType, var);
			// The SPIR-V builtin is a boolean. A function can declare the argument as a wider integer (a bool in memory
			// is a byte), and then uses it as one, so the value is converted to 1 or 0 of that type.
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			auto valueType = boolType;
			if (DynamicLLVM::LLVMGetTypeKind(parameterType) == LLVMIntegerTypeKind && DynamicLLVM::LLVMGetIntTypeWidth(parameterType) > 1) {
				valueType = llvmTypeToSPIRVType(builder, parameterType);
				load = builder.encodeOp(SPIRV::Opcode::Select, valueType, { load, integerConstantOfType(builder, valueType, 1), integerConstantOfType(builder, valueType, 0) });
			} else if (DynamicLLVM::LLVMGetTypeKind(parameterType) != LLVMIntegerTypeKind) {
				throw ImpossibleResultID("front_facing must be a bool");
			}
			_parameterIDs.push_back(load);
			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, valueType);
		} else if (kind == "air.barycentric_coord") {
			if (funcInfo.type != FunctionType::Fragment) {
				throw ImpossibleResultID("barycentric_coord is not a fragment input");
			}
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			auto width = DynamicLLVM::LLVMGetTypeKind(parameterType) == LLVMVectorTypeKind
				? DynamicLLVM::LLVMGetVectorSize(parameterType) : 0;
			if ((width != 2 && width != 3)
				|| DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMGetElementType(parameterType)) != LLVMFloatTypeKind) {
				throw ImpossibleResultID("barycentric_coord must be a float2 or float3");
			}
			const bool perspective = isMarked(parameterOperand, "air.perspective");
			const bool noPerspective = isMarked(parameterOperand, "air.no_perspective");
			if (!isMarked(parameterOperand, "air.center") || perspective == noPerspective) {
				throw ImpossibleResultID("barycentric_coord must use center_perspective or center_no_perspective");
			}
			auto vec3Type = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 3, floatType));
			auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, vec3Type, 8));
			auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Input);
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Builtin, {
				static_cast<uint32_t>(noPerspective ? SPIRV::BuiltinID::BaryCoordNoPerspKHR
					: SPIRV::BuiltinID::BaryCoordKHR) } });
			builder.referenceGlobalVariable(var);
			builder.requireCapability(SPIRV::Capability::FragmentBarycentricKHR);
			builder.requireExtension("SPV_KHR_fragment_shader_barycentric");
			auto load = builder.encodeLoad(vec3Type, var);
			auto x = builder.encodeCompositeExtract(floatType, load, { 0 });
			auto y = builder.encodeCompositeExtract(floatType, load, { 1 });
			auto valueType = llvmTypeToSPIRVType(builder, parameterType);
			SPIRV::ResultID value;
			if (width == 2) {
				value = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, valueType, { x, y });
			} else {
				auto sum = builder.encodeArithBinop(SPIRV::Opcode::FAdd, floatType, x, y);
				auto z = builder.encodeArithBinop(SPIRV::Opcode::FSub, floatType,
					builder.declareConstantScalar<float>(1.0f), sum);
				value = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, valueType, { x, y, z });
			}
			_parameterIDs.push_back(value);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, valueType);
		} else if (kind == "air.point_coord") {
			// the position of the fragment within the point being rasterized, [[point_coord]] in MSL: a float2
			auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
			if (DynamicLLVM::LLVMGetTypeKind(parameterType) != LLVMVectorTypeKind || DynamicLLVM::LLVMGetVectorSize(parameterType) != 2 ||
				DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMGetElementType(parameterType)) != LLVMFloatTypeKind) {
				throw ImpossibleResultID("point_coord must be a float2");
			}
			auto vec2Type = llvmTypeToSPIRVType(builder, parameterType);
			auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, vec2Type, 8));
			auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Input);
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Builtin, { static_cast<uint32_t>(SPIRV::BuiltinID::PointCoord) } });
			builder.referenceGlobalVariable(var);
			auto load = builder.encodeLoad(vec2Type, var);
			_parameterIDs.push_back(load);
			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, vec2Type);
		} else if (kind == "air.position") {
			auto load = builder.encodeLoad(vec4Type, fragCoordVar);
			_parameterIDs.push_back(load);
			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, vec4Type);
		} else if (kind == "air.fragment_input") {
			auto type = airArgumentType(parameterOperand);
			bool interpolationFunction = hasAIMDFlag(parameterOperand, "air.interpolation_function");
			auto wideType = widenedInterfaceType(builder, type);
			auto variableType = wideType != SPIRV::ResultIDInvalid ? wideType : type;
			auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, variableType, 8));
			auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Input);
			auto load = interpolationFunction ? var : builder.encodeLoad(variableType, var);
			if (!interpolationFunction && wideType != SPIRV::ResultIDInvalid) {
				load = convertInterfaceValue(builder, type, load);
			}

			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Location, { airInterfaceLocation(parameterOperand, paramLocation) } });
			recordVarying(parameterOperand, airInterfaceLocation(parameterOperand, paramLocation));
			++paramLocation;

			// The interpolation is spelled out per input (air.flat, air.no_perspective, air.centroid; the default is
			// air.perspective and air.center). An integer input is never interpolated, and Vulkan requires it to be
			// decorated Flat. air.sample is left at the pixel centre: it needs the sampleRateShading feature.
			{
				auto typeInfo = builder.reverseLookupType(type);
				if (typeInfo && typeInfo->backingType == SPIRV::Type::BackingType::Vector) {
					typeInfo = builder.reverseLookupType(typeInfo->targetType);
				}
				bool isFloat = typeInfo && typeInfo->backingType == SPIRV::Type::BackingType::FloatingPoint;
				if ((typeInfo && !isFloat) || hasAIMDFlag(parameterOperand, "air.flat")) {
					builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Flat, {} });
				} else {
					if (hasAIMDFlag(parameterOperand, "air.no_perspective")) {
						builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::NoPerspective, {} });
					}
					if (hasAIMDFlag(parameterOperand, "air.centroid")) {
						builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Centroid, {} });
					}
				}
			}

			builder.referenceGlobalVariable(var);

			_parameterIDs.push_back(load);

			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, interpolationFunction ? ptrType : type);
		} else if (kind == "air.vertex_input") {
			if (funcInfo.type == FunctionType::Kernel) {
				throw ImpossibleResultID("compute stage input attribute fetching is unsupported");
			}
			auto type = llvmTypeToSPIRVType(builder, funcParamTypes[i]);
			// Vulkan matches an input's numeric type against the vertex attribute format, so an unsigned
			// attribute needs an unsigned input. LLVM integers have no sign; the AIR type name keeps it.
			auto inputType = type;
			if (auto typeNameNode = findAIMDValue(parameterOperand, "air.arg_type_name")) {
				auto typeName = llvmMDStringToStringView(typeNameNode);
				if (typeName.substr(0, 4) == "uint" || typeName.substr(0, 6) == "ushort" || typeName.substr(0, 5) == "uchar" || typeName.substr(0, 5) == "ulong") {
					inputType = integerTypeWithSign(builder, type, false);
				}
			}
			// a 16-bit attribute is read into a 32-bit input of the same numeric type (see widenedInterfaceType())
			auto wideInputType = widenedInterfaceType(builder, inputType);
			auto variableType = wideInputType != SPIRV::ResultIDInvalid ? wideInputType : inputType;
			auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Input, variableType, 8));
			auto var = builder.addGlobalVariable(ptrType, SPIRV::StorageClass::Input);
			auto load = builder.encodeLoad(variableType, var);
			if (wideInputType != SPIRV::ResultIDInvalid) {
				load = convertInterfaceValue(builder, inputType, load);
			}
			if (inputType != type) {
				load = builder.encodeBitcast(type, load);
			}

			// find the location index info
			size_t infoIdx = 0;
			for (; infoIdx < parameterInfo.size(); ++infoIdx) {
				if (parameterInfo[infoIdx] && DynamicLLVM::LLVMIsAMDString(parameterInfo[infoIdx])) {
					auto str = llvmMDStringToStringView(parameterInfo[infoIdx]);

					if (str == "air.location_index") {
						break;
					}
				}
			}

			if (infoIdx >= parameterInfo.size()) {
				// a vertex attribute is identified by its location, there is nothing to fall back on
				throw ImpossibleResultID("air.vertex_input descriptor has no air.location_index");
			}

			uint32_t locationIndex = airParameterInteger(parameterInfo, infoIdx + 1);

			funcInfo.bindings.push_back(BindingInfo { BindingType::VertexInput, locationIndex, /* ignored: */ 0, /* ignored: */ TextureAccessType::Read, /* ignored: */ 0 });

			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Location, { locationIndex } });

			builder.referenceGlobalVariable(var);

			_parameterIDs.push_back(load);

			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, type);
		} else if (kind == "air.thread_index_in_simdgroup" || kind == "air.threads_per_simdgroup" || kind == "air.simdgroup_index_in_threadgroup"
				|| kind == "air.simdgroups_per_threadgroup" || kind == "air.dispatch_simdgroups_per_threadgroup") {
			// the subgroup of the invocation, as the number the parameter's integer type holds. A threadgroup has the
			// size given at dispatch (see air.threads_per_threadgroup), so the dispatch_ variant is the same.
			builder.requireCapability(SPIRV::Capability::GroupNonUniform);
			auto builtin = kind == "air.thread_index_in_simdgroup" ? SPIRV::BuiltinID::SubgroupLocalInvocationId
				: (kind == "air.threads_per_simdgroup" ? SPIRV::BuiltinID::SubgroupSize
				: (kind == "air.simdgroup_index_in_threadgroup" ? SPIRV::BuiltinID::SubgroupId : SPIRV::BuiltinID::NumSubgroups));
			auto type = llvmTypeToSPIRVType(builder, funcParamTypes[i]);
			auto load = asParameterType(computeInput(builtin, u32Type), type);
			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, type);
		} else if (kind == "air.thread_index_in_quadgroup" || kind == "air.quadgroup_index_in_threadgroup" || kind == "air.quadgroups_per_threadgroup"
				|| kind == "air.dispatch_quadgroups_per_threadgroup") {
			// the quad-groups are the groups of four consecutive lanes of a subgroup, and there are as many in a
			// threadgroup as its threads fill
			SPIRV::ResultID load;
			auto two = builder.declareConstantScalar<uint32_t>(2);
			if (kind == "air.thread_index_in_quadgroup" || kind == "air.quadgroup_index_in_threadgroup") {
				builder.requireCapability(SPIRV::Capability::GroupNonUniform);
				auto lane = computeInput(SPIRV::BuiltinID::SubgroupLocalInvocationId, u32Type);
				if (kind == "air.thread_index_in_quadgroup") {
					load = builder.encodeArithBinop(SPIRV::Opcode::BitwiseAnd, u32Type, lane, builder.declareConstantScalar<uint32_t>(3));
				} else {
					auto quadgroupsPerSubgroup = builder.encodeArithBinop(SPIRV::Opcode::ShiftRightLogical, u32Type, computeInput(SPIRV::BuiltinID::SubgroupSize, u32Type), two);
					auto firstQuadgroup = builder.encodeArithBinop(SPIRV::Opcode::IMul, u32Type, computeInput(SPIRV::BuiltinID::SubgroupId, u32Type), quadgroupsPerSubgroup);
					load = builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type, firstQuadgroup, builder.encodeArithBinop(SPIRV::Opcode::ShiftRightLogical, u32Type, lane, two));
				}
			} else {
				// the threadgroup size is the specialization constants the dispatch sets (see air.threads_per_threadgroup)
				auto threads = builder.encodeArithBinop(SPIRV::Opcode::IMul, u32Type, builder.encodeArithBinop(SPIRV::Opcode::IMul, u32Type, computeLocalSizeX, computeLocalSizeY), computeLocalSizeZ);
				load = builder.encodeArithBinop(SPIRV::Opcode::ShiftRightLogical, u32Type, builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type, threads, builder.declareConstantScalar<uint32_t>(3)), two);
			}
			auto type = llvmTypeToSPIRVType(builder, funcParamTypes[i]);
			load = asParameterType(load, type);
			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, type);
		} else if (kind == "air.thread_index_in_threadgroup") {
			auto type = llvmTypeToSPIRVType(builder, funcParamTypes[i]);
			auto load = asParameterType(computeInput(SPIRV::BuiltinID::LocalInvocationIndex, u32Type), type);
			builder.associateExistingResultID(load, llparamVal);
			builder.setResultType(load, type);
		} else if (kind == "air.thread_position_in_grid" || kind == "air.thread_position_in_threadgroup" || kind == "air.threadgroup_position_in_grid"
				|| kind == "air.threadgroups_per_grid" || kind == "air.threads_per_threadgroup" || kind == "air.dispatch_threads_per_threadgroup"
				|| kind == "air.threads_per_grid" || kind == "air.stage_in_grid_origin" || kind == "air.stage_in_grid_size") {
			auto type = llvmTypeToSPIRVType(builder, funcParamTypes[i]);
			SPIRV::ResultID load;
			if (kind == "air.thread_position_in_grid") {
				load = builder.encodeLoad(uvec3Type, globalInvocationIdVar);
			} else if (kind == "air.thread_position_in_threadgroup") {
				load = computeInput(SPIRV::BuiltinID::LocalInvocationId, uvec3Type);
			} else if (kind == "air.threadgroup_position_in_grid") {
				load = computeInput(SPIRV::BuiltinID::WorkgroupId, uvec3Type);
			} else if (kind == "air.threadgroups_per_grid") {
				load = computeInput(SPIRV::BuiltinID::NumWorkgroups, uvec3Type);
			} else if (kind == "air.stage_in_grid_origin" || kind == "air.stage_in_grid_size") {
				if (funcInfo.type != FunctionType::Kernel) {
					throw ImpossibleResultID("stage-in regions require a compute kernel");
				}
				const uint32_t first = kind == "air.stage_in_grid_origin" ? 0 : 3;
				funcInfo.readsStageInRegion = regionBinding == StageInRegionBinding::BufferAddress;
				if (funcInfo.readsStageInRegion) {
					// Read at dispatch time so an earlier GPU command can produce the indirect region.
					auto block = pushConstantBlock();
					auto addressType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
						SPIRV::StorageClass::PushConstant, stageInRegionPointerType, 8));
					auto region = builder.encodeLoad(stageInRegionPointerType, builder.encodeAccessChain(addressType,
						block, { builder.declareConstantScalar<uint32_t>(2) }));
					auto wordType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
						SPIRV::StorageClass::PhysicalStorageBuffer, u32Type, 8));
					std::vector<SPIRV::ResultID> values;
					for (uint32_t i = 0; i < 3; ++i) {
						auto word = builder.encodeAccessChain(wordType, region, { builder.declareConstantScalar<uint32_t>(first + i) });
						values.push_back(builder.encodeLoad(u32Type, word, 4));
					}
					load = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, uvec3Type, values);
				} else {
					std::array<uint32_t, 6> ids;
					for (uint32_t id = 0; id < ids.size(); ++id) {
						ids[id] = firstStageInRegionSpecializationID + id;
					}
					funcInfo.stageInRegionSpecializationIDs = ids;
					load = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, uvec3Type, {
						builder.declareConstantScalar<uint32_t>(0, ids[first]),
						builder.declareConstantScalar<uint32_t>(0, ids[first + 1]),
						builder.declareConstantScalar<uint32_t>(0, ids[first + 2]),
					});
				}
			} else {
				// the threadgroup size is the specialization constants the dispatch sets. A threadgroup that the edge of the
				// grid cuts has that size too, so the size given at dispatch is the same.
				load = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, uvec3Type, { computeLocalSizeX, computeLocalSizeY, computeLocalSizeZ });
				if (kind == "air.threads_per_grid") {
					load = builder.encodeArithBinop(SPIRV::Opcode::IMul, uvec3Type, load, computeInput(SPIRV::BuiltinID::NumWorkgroups, uvec3Type));
					if (!hasWorkgroupBarrier(_function)) {
						// A dispatch of threads over a grid that the threadgroups cut covers more threads than the grid has;
						// the grid size specialization constants (see masksGrid) hold the grid's own size, and are the
						// largest value when the dispatch is of whole threadgroups.
						auto gridSize = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, uvec3Type, {
							builder.declareConstantScalar<uint32_t>(UINT32_MAX, firstGridSizeSpecializationID),
							builder.declareConstantScalar<uint32_t>(UINT32_MAX, firstGridSizeSpecializationID + 1),
							builder.declareConstantScalar<uint32_t>(UINT32_MAX, firstGridSizeSpecializationID + 2),
						});
						load = builder.encodeGLSLOp(SPIRV::GLSLOpcode::UMin, uvec3Type, { load, gridSize });
					}
				}
			}
			auto typeInst = *builder.reverseLookupType(type);
			auto target = load;
			auto resultType = uvec3Type;

			// it's not clear what should happen with less than 3-component vectors (at least i can't find any documentation on it);
			// they could either be restricted to fewer dimensions (i.e. only X or only X and Y)
			// or have omitted dimensions multiplied and added in to the available dimensions (e.g. Y = Y + (max Y * Z)),
			// but the first approach is more likely so that's what we assume
			if (typeInst.backingType == SPIRV::Type::BackingType::Integer) {
				// extract just the X component
				target = builder.encodeCompositeExtract(u32Type, load, { 0 });
				resultType = u32Type;
			} else if (typeInst.entryCount == 2) {
				// extract the X and Y components
				auto uvec2Type = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 2, u32Type));
				target = builder.encodeVectorShuffle(uvec2Type, load, load, { 0, 1 });
				resultType = uvec2Type;
			}

			// the parameter's LLVM type has no signedness and maps to a signed integer, while the builtins are unsigned
			if (resultType != type) {
				auto elementOf = [&](const SPIRV::Type& inst) { return inst.backingType == SPIRV::Type::BackingType::Vector ? *builder.reverseLookupType(inst.targetType) : inst; };
				bool sameWidth = elementOf(*builder.reverseLookupType(resultType)).scalarWidth == elementOf(typeInst).scalarWidth;
				target = sameWidth ? builder.encodeBitcast(type, target) : builder.encodeUConvert(type, target);
				resultType = type;
			}

			builder.associateExistingResultID(target, llparamVal);
			builder.setResultType(target, resultType);
		} else if (kind == "air.imageblock_data" && funcInfo.type == FunctionType::Fragment) {
			funcInfo.fragmentImageblock = true;
			auto parameterType = airArgumentType(parameterOperands[i]);
			auto value = builder.declareNullValue(parameterType);
			builder.associateExistingResultID(value, llparamVal);
			builder.setResultType(value, parameterType);
			_parameterIDs.push_back(value);
		} else if (kind == "air.render_target") {
			if (funcInfo.type != FunctionType::Fragment) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " reads a color attachment, and only a fragment function can");
			}
			// read below, once the textures and samplers have their bindings
		} else if (kind != "air.texture" && kind != "air.sampler" && DynamicLLVM::LLVMGetFirstUse(llparam)) {
			// textures and samplers are bound below; anything else that is used would be a value without a translation
			throw ImpossibleResultID("argument " + std::to_string(i) + " of kind " + std::string(kind) + " is not supported");
		}
	}

	// Varyings are paired by name and type only when every one of the function has the generated key that says both.
	// With any other (a user(...) attribute, a key of another form) the function
	// keeps the locations it has: relocating only some could put two at one location, and what is not known to be
	// paired by name stays paired by position, as it was before there was any pairing.
	if (stageInterfacePositional) {
		funcInfo.stageInterface.clear();
	}

	// The parameters that are an array of textures or samplers (array<texture2d<float>, N> [[texture(n)]]): AIR passes a
	// pointer to an array of N handles, whose elements are loaded where they are used. Each is one binding of N descriptors,
	// for the Metal indices from n on.
	struct ResourceArray {
		uint32_t length = 0;
		size_t binding = 0;  // in funcInfo.bindings
		SPIRV::ResultID variable = SPIRV::ResultIDInvalid;
		SPIRV::ResultID elementType = SPIRV::ResultIDInvalid;
	};
	std::unordered_map<LLVMValueRef, ResourceArray> resourceArrays;
	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		auto parameterInfo = airParameterOperands(parameterOperands[i]);
		auto kind = airParameterKind(parameterInfo);
		if (kind != "air.texture" && kind != "air.sampler") {
			continue;
		}
		auto typeNameNode = findAIMDValue(parameterOperands[i], "air.arg_type_name");
		if (!typeNameNode || arrayElementTypeName(llvmMDStringToStringView(typeNameNode)).empty()) {
			continue;
		}
		// the location is the first index and the number of them
		int64_t length = 0;
		for (size_t idx = 0; idx < parameterInfo.size(); ++idx) {
			if (parameterInfo[idx] && DynamicLLVM::LLVMIsAMDString(parameterInfo[idx]) && llvmMDStringToStringView(parameterInfo[idx]) == "air.location_index") {
				length = airParameterInteger(parameterInfo, idx + 2);
			}
		}
		if (length < 1 || length > 128) {
			throw ImpossibleResultID("argument " + std::to_string(i) + " is an array of " + std::to_string(length) + " textures or samplers");
		}
		resourceArrays[DynamicLLVM::LLVMGetParam(_function, i)].length = static_cast<uint32_t>(length);
	}
	// the array of resourceArrays that `value` is an element of, loaded from it; nullptr for any other value
	auto loadedArray = [&](LLVMValueRef value) -> LLVMValueRef {
		if (!DynamicLLVM::LLVMIsALoadInst(value)) {
			return nullptr;
		}
		auto array = argumentPointedInto(DynamicLLVM::LLVMGetOperand(value, 0));
		return array && resourceArrays.count(array) ? array : nullptr;
	};

	// A texture parameter that a write or a read names a level other than 0 of, which may only be known when the kernel runs. Vulkan
	// binds one level per storage image, so such a texture is declared as an array of images, one per level.
	std::unordered_set<LLVMValueRef> dynamicLevelTextures;
	if (_function) {
		for (auto block = DynamicLLVM::LLVMGetFirstBasicBlock(_function); block; block = DynamicLLVM::LLVMGetNextBasicBlock(block)) {
			for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(block); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
				if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
					continue;
				}
				auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
				if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind) {
					continue;
				}
				size_t calleeNameLength = 0;
				auto calleeName = DynamicLLVM::LLVMGetValueName2(callee, &calleeNameLength);
				std::string_view accessName(calleeName ? calleeName : "", calleeNameLength);
				bool isWrite = accessName.substr(0, 18) == "air.write_texture_";
				if (!isWrite && accessName.substr(0, 17) != "air.read_texture_") {
					continue;
				}
				// a read of a texture that is only read names a read sampler (a pointer), and takes the level as a
				// sampled image does
				if (!isWrite && DynamicLLVM::LLVMGetNumOperands(inst) > 2) {
					auto second = DynamicLLVM::LLVMGetOperand(inst, 1);
					if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(second)) == LLVMPointerTypeKind) {
						continue;
					}
				}
				// write(texture, coordinates, [face,] [layer,] color, level, ...) and read(texture, coordinates, [face,]
				// [layer,] level, ...): a cube has a face operand, an array a layer
				unsigned layerOperands = (accessName.find("_cube") != accessName.npos ? 1 : 0) + (accessName.find("_array") != accessName.npos ? 1 : 0);
				unsigned levelIndex = (isWrite ? 3 : 2) + layerOperands;
				if (levelIndex >= static_cast<unsigned>(DynamicLLVM::LLVMGetNumOperands(inst)) - 1) {
					continue;
				}
				auto level = DynamicLLVM::LLVMGetOperand(inst, levelIndex);
				if (!DynamicLLVM::LLVMIsAConstantInt(level) || DynamicLLVM::LLVMConstIntGetZExtValue(level) != 0) {
					auto texture = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto array = loadedArray(texture);
					dynamicLevelTextures.insert(array ? array : texture);
				}
			}
		}
	}

	// now look for textures and assign bindings for them
	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		auto& parameterOperand = parameterOperands[i];

		// info[0] is the parameter index
		// info[1] is the kind
		// everything after that depends on the kind
		auto parameterInfo = airParameterOperands(parameterOperand);

		auto kind = airParameterKind(parameterInfo);

		if (kind == "air.texture") {
			// find the location index info, determine the access type, and find the arg type info
			size_t infoIdx = SIZE_MAX;
			TextureAccessType accessType = TextureAccessType::Sample;
			size_t argTypeIdx = SIZE_MAX;
			for (size_t idx = 0; idx < parameterInfo.size(); ++idx) {
				if (parameterInfo[idx] && DynamicLLVM::LLVMIsAMDString(parameterInfo[idx])) {
					auto str = llvmMDStringToStringView(parameterInfo[idx]);

					if (str == "air.location_index") {
						infoIdx = idx;
					} else if (str == "air.sample") {
						accessType = TextureAccessType::Sample;
					} else if (str == "air.arg_type_name") {
						argTypeIdx = idx;
					}
				}
			}

			if (infoIdx >= parameterInfo.size()) {
				// weird, location index info not found
				throw ImpossibleResultID("a texture or sampler description has no air.location_index");
			}

			if (argTypeIdx >= parameterInfo.size()) {
				throw ImpossibleResultID("a texture description has no air.arg_type_name");
			}

			uint32_t bindingIndex = airParameterInteger(parameterInfo, infoIdx + 1);
			auto argType = airParameterString(parameterInfo, argTypeIdx + 1);
			auto resourceArray = resourceArrays.find(DynamicLLVM::LLVMGetParam(_function, i));
			const uint32_t arrayLength = resourceArray != resourceArrays.end() ? resourceArray->second.length : 1;
			if (resourceArray != resourceArrays.end()) {
				argType = arrayElementTypeName(argType);
			}
			auto firstAngle = argType.find('<');
			auto lastAngle = argType.find('>');
			auto comma = argType.find(',');
			auto notWhitespace = comma == argType.npos ? argType.npos : argType.find_first_not_of(" ", comma + 1);
			// the type name has the form class<sample type, access>
			if (firstAngle == argType.npos || comma == argType.npos || lastAngle == argType.npos || notWhitespace == argType.npos
				|| !(firstAngle < comma && comma < notWhitespace && notWhitespace < lastAngle)) {
				throw ImpossibleResultID("malformed texture type name " + std::string(argType));
			}

			std::string_view textureClassName(argType.data(), firstAngle);
			std::string_view sampleTypeName(argType.data() + (firstAngle + 1), comma - (firstAngle + 1));
			std::string_view accessTypeName(argType.data() + notWhitespace, lastAngle - notWhitespace);

			// A texture that is written is a storage image; one that is only read by integer coordinate is
			// TextureAccessType::Fetch (bound as a sampled image, and as a 2D face-array view for cubes because
			// OpImageFetch takes no cube image).
			if (accessTypeName == "write") {
				accessType = TextureAccessType::Write;
			} else if (accessTypeName == "read_write") {
				accessType = TextureAccessType::ReadWrite;
			} else if (accessTypeName == "read") {
				accessType = TextureAccessType::Fetch;
			}

			// a texture_buffer is a range of a buffer bound as a texel buffer, not an image
			bool texelBuffer = textureClassName == "texture_buffer";
			if (texelBuffer && resourceArray != resourceArrays.end()) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " is an array of texture_buffer, which is not supported");
			}
			bool levelArray = !texelBuffer && (accessType == TextureAccessType::Write || accessType == TextureAccessType::ReadWrite) && dynamicLevelTextures.count(DynamicLLVM::LLVMGetParam(_function, i)) != 0;
			funcInfo.bindings.push_back(BindingInfo { BindingType::Texture, bindingIndex, internalBindingIndex, accessType, 0, texelBuffer, levelArray ? storageLevelArraySize : 1, false, arrayLength });

			bool atomicTexture = textureUsedAtomically(DynamicLLVM::LLVMGetParam(_function, i));
			auto imageType = textureImageType(builder, textureClassName, sampleTypeName, accessType, atomicTexture);
			auto declaredType = imageType;
			if (levelArray || resourceArray != resourceArrays.end()) {
				// an array of opaque images has no layout
				const uint32_t images = (levelArray ? storageLevelArraySize : 1) * arrayLength;
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, imageType, images, 8 * images, 8);
				arrayType.layoutFree = true;
				declaredType = builder.declareType(arrayType);
			}
			auto imagePtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, declaredType, 8));
			auto var = builder.addGlobalVariable(imagePtrType, SPIRV::StorageClass::UniformConstant);
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { funcInfo.type == FunctionType::Fragment ? 1u : 0u } });
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(internalBindingIndex) } });

			builder.referenceGlobalVariable(var);

			_parameterIDs.push_back(var);
			textureBindingOfVariable[var] = funcInfo.bindings.size() - 1;
			if (resourceArray != resourceArrays.end()) {
				resourceArray->second.binding = funcInfo.bindings.size() - 1;
				resourceArray->second.variable = var;
				resourceArray->second.elementType = imageType;
			}

			builder.associateExistingResultID(var, reinterpret_cast<uintptr_t>(DynamicLLVM::LLVMGetParam(_function, i)));
			builder.setResultType(var, imagePtrType);

			++internalBindingIndex;

			if (accessType == TextureAccessType::Sample && arrayLength == 1 && textureClassName.substr(0, 11) == "texturecube"
				&& isReadByCoordinates(DynamicLLVM::LLVMGetParam(_function, i))) {
				funcInfo.bindings.push_back(BindingInfo { BindingType::Texture, bindingIndex, internalBindingIndex, TextureAccessType::Fetch, 0, false, 1, false, 1 });
				auto facesType = textureImageType(builder, textureClassName, sampleTypeName, TextureAccessType::Fetch, false);
				auto facesPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, facesType, 8));
				auto faces = builder.addGlobalVariable(facesPtrType, SPIRV::StorageClass::UniformConstant);
				builder.addDecoration(faces, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { funcInfo.type == FunctionType::Fragment ? 1u : 0u } });
				builder.addDecoration(faces, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(internalBindingIndex) } });
				builder.referenceGlobalVariable(faces);
				_parameterIDs.push_back(faces);
				textureBindingOfVariable[faces] = funcInfo.bindings.size() - 1;
				cubeFaceVariables[DynamicLLVM::LLVMGetParam(_function, i)] = faces;
				builder.setResultType(faces, facesPtrType);
				++internalBindingIndex;
			}
		}
	}

	// now look for samplers and assign bindings for them
	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		auto& parameterOperand = parameterOperands[i];

		// info[0] is the parameter index
		// info[1] is the kind
		// everything after that depends on the kind
		auto parameterInfo = airParameterOperands(parameterOperand);

		auto kind = airParameterKind(parameterInfo);

		if (kind == "air.sampler") {
			// find the location index info
			size_t infoIdx = 0;
			for (; infoIdx < parameterInfo.size(); ++infoIdx) {
				if (parameterInfo[infoIdx] && DynamicLLVM::LLVMIsAMDString(parameterInfo[infoIdx])) {
					auto str = llvmMDStringToStringView(parameterInfo[infoIdx]);

					if (str == "air.location_index") {
						break;
					}
				}
			}

			if (infoIdx >= parameterInfo.size()) {
				// weird, location index info not found
				throw ImpossibleResultID("a texture or sampler description has no air.location_index");
			}

			uint32_t bindingIndex = airParameterInteger(parameterInfo, infoIdx + 1);

			auto resourceArray = resourceArrays.find(DynamicLLVM::LLVMGetParam(_function, i));
			const uint32_t arrayLength = resourceArray != resourceArrays.end() ? resourceArray->second.length : 1;
			funcInfo.bindings.push_back(BindingInfo { BindingType::Sampler, bindingIndex, internalBindingIndex, /* ignored: */ TextureAccessType::Read, /* ignored: */ SIZE_MAX, false, 1, false, arrayLength });

			auto samplerType = builder.declareType(SPIRV::Type(SPIRV::Type::SamplerTag {}));
			auto declaredType = samplerType;
			if (resourceArray != resourceArrays.end()) {
				SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, samplerType, arrayLength, 8 * arrayLength, 8);
				arrayType.layoutFree = true;
				declaredType = builder.declareType(arrayType);
			}
			auto samplerPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, declaredType, 8));
			auto var = builder.addGlobalVariable(samplerPtrType, SPIRV::StorageClass::UniformConstant);
			if (resourceArray != resourceArrays.end()) {
				resourceArray->second.binding = funcInfo.bindings.size() - 1;
				resourceArray->second.variable = var;
				resourceArray->second.elementType = samplerType;
			}
			//auto load = builder.encodeLoad(samplerType, var);

			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { funcInfo.type == FunctionType::Fragment ? 1u : 0u } });
			builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(internalBindingIndex) } });

			builder.referenceGlobalVariable(var);

			_parameterIDs.push_back(var);

			builder.associateExistingResultID(var, reinterpret_cast<uintptr_t>(DynamicLLVM::LLVMGetParam(_function, i)));
			builder.setResultType(var, samplerPtrType);

			++internalBindingIndex;
		}
	}

	// Framebuffer fetch: a fragment function argument [[color(n)]] is what the color attachment n holds at the fragment.
	// It is read from a subpass input whose InputAttachmentIndex is n; Indium makes the attachments of the render pass
	// its input attachments when a pipeline that reads one is set (BindingType::InputAttachment). Only an argument that
	// is used is bound.
	for (size_t i = 0; i < parameterOperands.size(); ++i) {
		auto parameterInfo = airParameterOperands(parameterOperands[i]);
		auto llparam = DynamicLLVM::LLVMGetParam(_function, i);
		if (airParameterKind(parameterInfo) != "air.render_target" || !DynamicLLVM::LLVMGetFirstUse(llparam)) {
			continue;
		}
		auto attachment = airParameterInteger(parameterInfo, 2);
		if (attachment < 0 || attachment >= 8) {
			throw ImpossibleResultID("argument " + std::to_string(i) + " reads color attachment " + std::to_string(attachment) + ", and there are eight");
		}
		auto parameterType = DynamicLLVM::LLVMTypeOf(llparam);
		bool vector = DynamicLLVM::LLVMGetTypeKind(parameterType) == LLVMVectorTypeKind;
		auto llvmComponent = vector ? DynamicLLVM::LLVMGetElementType(parameterType) : parameterType;
		unsigned componentCount = vector ? DynamicLLVM::LLVMGetVectorSize(parameterType) : 1;
		auto componentKind = DynamicLLVM::LLVMGetTypeKind(llvmComponent);
		bool isFloat = componentKind == LLVMFloatTypeKind || componentKind == LLVMHalfTypeKind;
		if ((!isFloat && componentKind != LLVMIntegerTypeKind) || componentCount > 4) {
			throw ImpossibleResultID("argument " + std::to_string(i) + " reads a color attachment as a type it cannot have");
		}
		bool isUnsigned = false;
		if (auto typeNameNode = findAIMDValue(parameterOperands[i], "air.arg_type_name")) {
			isUnsigned = llvmMDStringToStringView(typeNameNode).substr(0, 1) == "u";
		}
		// the subpass input has the 32-bit component type of the attachment's numeric format
		auto sampleType = isFloat ? builder.declareType(SPIRV::Type(SPIRV::Type::FloatTag {}, 32)) : builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, !isUnsigned));
		auto imageType = builder.declareType(SPIRV::Type(SPIRV::Type::ImageTag {}, sampleType, sampleType, SPIRV::Dim::eSubpassData, 0, false, false, 2, SPIRV::ImageFormat::Unknown));
		auto imagePtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, imageType, 8));
		auto var = builder.addGlobalVariable(imagePtrType, SPIRV::StorageClass::UniformConstant);
		builder.requireCapability(SPIRV::Capability::InputAttachment);
		builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { 1u } });
		builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(internalBindingIndex) } });
		builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::InputAttachmentIndex, { static_cast<uint32_t>(attachment) } });
		builder.referenceGlobalVariable(var);
		funcInfo.bindings.push_back(BindingInfo { BindingType::InputAttachment, static_cast<size_t>(attachment), internalBindingIndex, /* ignored: */ TextureAccessType::Read, /* ignored: */ 0 });
		++internalBindingIndex;

		auto int32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, true));
		auto texelType = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 4, sampleType));
		auto image = builder.encodeLoad(imageType, var);
		auto origin = builder.declareNullValue(builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 2, int32Type)));
		auto texel = builder.encodeOp(SPIRV::Opcode::ImageRead, texelType, { image, origin });
		// as many components as the argument has, of its width
		auto readType = componentCount == 1 ? sampleType : builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, componentCount, sampleType));
		auto value = texel;
		if (componentCount == 1) {
			value = builder.encodeCompositeExtract(sampleType, texel, { 0 });
		} else if (componentCount < 4) {
			std::vector<uint32_t> components;
			for (unsigned c = 0; c < componentCount; ++c) {
				components.push_back(c);
			}
			value = builder.encodeVectorShuffle(readType, texel, texel, components);
		}
		auto type = llvmTypeToSPIRVType(builder, parameterType);
		if (type != readType) {
			if (isFloat) {
				value = builder.encodeFConvert(type, value);
			} else if (DynamicLLVM::LLVMGetIntTypeWidth(llvmComponent) > 32) {
				throw ImpossibleResultID("argument " + std::to_string(i) + " reads a color attachment as a type it cannot have");
			} else if (DynamicLLVM::LLVMGetIntTypeWidth(llvmComponent) == 32) {
				// LLVM integers have no sign and translate to signed ones; the bits are the attachment's either way
				value = builder.encodeBitcast(type, value);
			} else {
				auto sameSign = isUnsigned ? integerTypeWithSign(builder, type, false) : type;
				value = builder.encodeOp(isUnsigned ? SPIRV::Opcode::UConvert : SPIRV::Opcode::SConvert, sameSign, { value });
				if (sameSign != type) {
					value = builder.encodeBitcast(type, value);
				}
			}
		}
		builder.associateExistingResultID(value, reinterpret_cast<uintptr_t>(llparam));
		builder.setResultType(value, type);
	}

	// declares the Vulkan-side sampler for one embedded (constant) sampler state and returns its variable; when `key` is set, it is the
	// LLVM value the shader refers to it by
	// the variables of the constant samplers that take coordinates in texels (coord::pixel)
	std::unordered_set<SPIRV::ResultID> pixelSamplers;
	auto declareEmbeddedSampler = [&](uint64_t val, std::optional<uintptr_t> key) {
		// bit positions of each state component (excluding the end point):
		//   S address mode = [0, 3]
		//   T address mode = [3, 6]
		//   R address mode = [6, 9]
		//   magnification filter = [9, 11]
		//   minification filter = [11, 13]
		//   mipmap filter = [13, 15]
		//   uses normalized coords = [15, 16]
		//   compare function = [16, 20]
		//   anisotropy level = [20, 24]
		//   LOD minimum = [24, 40]
		//   LOD maximum = [40, 56]
		//   border color = [56, 58]

		uint8_t sAddrMode = val & 0x07;
		uint8_t tAddrMode = (val >> 3) & 0x07;
		uint8_t rAddrMode = (val >> 6) & 0x07;
		uint8_t magFilter = (val >> 9) & 0x03;
		uint8_t minFilter = (val >> 11) & 0x03;
		uint8_t mipmapFilter = (val >> 13) & 0x03;
		bool usesNormalizedCoords = (val & (1ull << 15)) == 0; // if bit 15 is 0, normalized coords are used; if it's 1, unnormalized coords are used
		uint8_t compareFunction = (val >> 16) & 0x0f;
		uint8_t anisotropyLevel = ((val >> 20) & 0x0f) + 1;
		uint8_t borderColor = (val >> 56) & 0x03;

		// the LOD values are actually floats that have been truncated to half-floats and then bitcast to uint16s,
		// so we need to do a little conversion to get them back as a floats
		uint16_t lodMinU16 = (val >> 24) & 0xffff;
		uint16_t lodMaxU16 = (val >> 40) & 0xffff;

		Float16 lodMinHalf;
		Float16 lodMaxHalf;

		// technically UB, but it's fine
		memcpy(&lodMinHalf, &lodMinU16, sizeof(lodMinHalf));
		memcpy(&lodMaxHalf, &lodMaxU16, sizeof(lodMaxHalf));

		float lodMin = lodMinHalf;
		float lodMax = lodMaxHalf;

		auto embeddedSamplerIndex = funcInfo.embeddedSamplers.size();
		funcInfo.embeddedSamplers.push_back(EmbeddedSampler {
			static_cast<EmbeddedSampler::AddressMode>(sAddrMode),
			static_cast<EmbeddedSampler::AddressMode>(tAddrMode),
			static_cast<EmbeddedSampler::AddressMode>(rAddrMode),
			static_cast<EmbeddedSampler::Filter>(magFilter),
			static_cast<EmbeddedSampler::Filter>(minFilter),
			static_cast<EmbeddedSampler::MipFilter>(mipmapFilter),
			usesNormalizedCoords,
			static_cast<EmbeddedSampler::CompareFunction>(compareFunction),
			anisotropyLevel,
			static_cast<EmbeddedSampler::BorderColor>(borderColor),
			lodMin,
			lodMax,
		});

		funcInfo.bindings.push_back(BindingInfo { BindingType::Sampler, SIZE_MAX, internalBindingIndex, /* ignored: */ TextureAccessType::Read, embeddedSamplerIndex });

		auto samplerType = builder.declareType(SPIRV::Type(SPIRV::Type::SamplerTag {}));
		auto samplerPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, samplerType, 8));
		auto var = builder.addGlobalVariable(samplerPtrType, SPIRV::StorageClass::UniformConstant);
		//auto load = builder.encodeLoad(samplerType, var);

		builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { funcInfo.type == FunctionType::Fragment ? 1u : 0u } });
		builder.addDecoration(var, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(internalBindingIndex) } });

		builder.referenceGlobalVariable(var);

		_parameterIDs.push_back(var);
		if (!usesNormalizedCoords) {
			pixelSamplers.insert(var);
		}

		if (key) {
			builder.associateExistingResultID(var, *key);
		}
		builder.setResultType(var, samplerPtrType);

		++internalBindingIndex;
		return var;
	};

	// find global sampler variables
	//
	// unlike Vulkan/SPIR-V, Metal allows you to declare/define samplers within the shader itself. fortunately for us, any such samplers
	// must be constexprs; when compiled, they're saved as global constants and referenced by an "air.sampler_states" metadata node.
	// this means we can find them, extract their values, and push this to the output info for Indium to pass to Vulkan.
	if (auto samplerStatesMD = DynamicLLVM::LLVMGetNamedMetadata(_module.get(), "air.sampler_states", sizeof("air.sampler_states") - 1)) {
		// get the operands
		std::vector<LLVMValueRef> operands(DynamicLLVM::LLVMGetNamedMetadataNumOperands(_module.get(), "air.sampler_states"));
		DynamicLLVM::LLVMGetNamedMetadataOperands(_module.get(), "air.sampler_states", operands.data());

		// each operand contains "air.sampler_state" followed by a reference to a sampler state
		for (const auto& operand: operands) {
			std::vector<LLVMValueRef> suboperands(DynamicLLVM::LLVMGetMDNodeNumOperands(operand));
			DynamicLLVM::LLVMGetMDNodeOperands(operand, suboperands.data());

			auto val = airSamplerStateWord(DynamicLLVM::LLVMGetInitializer(suboperands[1]));

			declareEmbeddedSampler(val, reinterpret_cast<uintptr_t>(suboperands[1]));
		}
	}

	// a constant sampler can also be referenced directly as an integer-to-pointer constant expression holding the same
	// packed state, rather than through a global variable. declare one sampler per distinct expression before the body is translated.
	// the expression is shared by every function in the library, so each function keeps its own variables.
	std::unordered_map<LLVMValueRef, SPIRV::ResultID> constantSamplers;
	std::unordered_set<LLVMValueRef> readSamplerCalls;
	for (LLVMBasicBlockRef bb = DynamicLLVM::LLVMGetFirstBasicBlock(_function); bb != nullptr; bb = DynamicLLVM::LLVMGetNextBasicBlock(bb)) {
		for (LLVMValueRef inst = DynamicLLVM::LLVMGetFirstInstruction(bb); inst != nullptr; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			auto operandCount = DynamicLLVM::LLVMGetNumOperands(inst);
			for (int i = 0; i < operandCount; ++i) {
				auto operand = DynamicLLVM::LLVMGetOperand(inst, i);
				if (DynamicLLVM::LLVMGetValueKind(operand) != LLVMConstantExprValueKind
					|| DynamicLLVM::LLVMGetConstOpcode(operand) != LLVMIntToPtr
					|| DynamicLLVM::LLVMGetPointerAddressSpace(DynamicLLVM::LLVMTypeOf(operand)) != 2
					|| constantSamplers.count(operand))
				{
					continue;
				}
				auto packed = DynamicLLVM::LLVMGetOperand(operand, 0);
				if (!DynamicLLVM::LLVMIsAConstantInt(packed) || DynamicLLVM::LLVMGetIntTypeWidth(DynamicLLVM::LLVMTypeOf(packed)) != 64) {
					throw ImpossibleResultID("constant sampler expression does not hold a 64-bit constant");
				}
				constantSamplers[operand] = declareEmbeddedSampler(DynamicLLVM::LLVMConstIntGetZExtValue(packed), std::nullopt);
			}
		}
	}

	if (_implicitImageblockDescription) {
		std::set<size_t> usedTextureIndices;
		for (const auto& binding: funcInfo.bindings) {
			if (binding.type != BindingType::Texture || binding.index == SIZE_MAX) continue;
			for (size_t element = 0; element < binding.arrayLength; ++element) usedTextureIndices.insert(binding.index + element);
		}
		for (auto attachment: airTileAttachments(_implicitImageblockDescription)) {
			if (tileImages.count(attachment.attachment)) throw ImpossibleResultID("implicit imageblock repeats an attachment");
			size_t textureIndex = 128;
			while (textureIndex && usedTextureIndices.count(textureIndex - 1)) --textureIndex;
			if (!textureIndex) throw ImpossibleResultID("implicit imageblock attachments leave no texture index available");
			attachment.textureIndex = --textureIndex;
			usedTextureIndices.insert(textureIndex);

			std::string_view base;
			size_t components = 0;
			if (!splitMetalTypeName(attachment.typeName, base, components) || components < 1 || components > 4
				|| (base != "half" && base != "float" && base != "int" && base != "uint")) {
				throw ImpossibleResultID("unsupported implicit imageblock member type " + attachment.typeName);
			}
			auto sampled = base == "half" ? std::string_view("float") : base;
			auto imageType = textureImageType(builder, "texture2d", sampled, TextureAccessType::ReadWrite);
			auto image = *builder.reverseLookupType(imageType);
			auto texelType = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 4, image.targetType));
			auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, imageType, 8));
			auto variable = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::UniformConstant);
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { 0 } });
			builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(internalBindingIndex) } });
			builder.referenceGlobalVariable(variable);
			builder.setResultType(variable, pointerType);
			funcInfo.bindings.push_back(BindingInfo { BindingType::Texture, textureIndex, internalBindingIndex,
				TextureAccessType::ReadWrite });
			textureBindingOfVariable[variable] = funcInfo.bindings.size() - 1;
			funcInfo.tileAttachments.push_back(attachment);
			tileImages.emplace(attachment.attachment, TileImage { variable, imageType, texelType, attachment.typeName });
			++internalBindingIndex;
		}
	}

	// Textures and samplers that are members of an argument buffer are loaded from its memory: the member holds the
	// resource's ID (gpuResourceID), whose low 32 bits are its element of the resource heap (see resourceHeapSet). The
	// loads whose value a texture intrinsic takes as its texture or its sampler are found here; each becomes the element
	// it names, masked to the size of the heap, and each intrinsic accesses the heap's view of the type it needs there.
	std::unordered_set<LLVMValueRef> heapTextureLoads;
	std::unordered_set<LLVMValueRef> heapSamplerLoads;
	std::unordered_set<LLVMValueRef> heapWrittenTextures;
	std::unordered_set<LLVMValueRef> heapComparisonSamplers;
	std::unordered_map<LLVMValueRef, SPIRV::ResultID> heapIndices;
	std::map<std::pair<SPIRV::ResultID, ResourceHeapBinding>, SPIRV::ResultID> heapVariables;
	std::unordered_set<SPIRV::ResultID> nonUniformHeapPointers;
	for (LLVMBasicBlockRef bb = DynamicLLVM::LLVMGetFirstBasicBlock(_function); bb != nullptr; bb = DynamicLLVM::LLVMGetNextBasicBlock(bb)) {
		for (LLVMValueRef inst = DynamicLLVM::LLVMGetFirstInstruction(bb); inst != nullptr; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
				continue;
			}
			auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
			if (!callee || DynamicLLVM::LLVMGetValueKind(callee) != LLVMFunctionValueKind) {
				continue;
			}
			size_t calleeNameLength = 0;
			auto calleeName = DynamicLLVM::LLVMGetValueName2(callee, &calleeNameLength);
			std::string_view callName(calleeName ? calleeName : "", calleeName ? calleeNameLength : 0);
			std::string_view rest;
			bool depth = false;
			auto kind = textureIntrinsicKind(callName, rest, depth);
			if (kind == TextureIntrinsicKind::None || DynamicLLVM::LLVMGetNumOperands(inst) < 2) {
				continue;
			}
			auto texture = DynamicLLVM::LLVMGetOperand(inst, 0);
			if (DynamicLLVM::LLVMIsALoadInst(texture) && !loadedArray(texture)) {
				heapTextureLoads.insert(texture);
				if (kind == TextureIntrinsicKind::Write) {
					heapWrittenTextures.insert(texture);
				}
			}
			bool takesSampler = callName.substr(0, 11) == "air.sample_" || callName.substr(0, 11) == "air.gather_" || callName.substr(0, 14) == "air.calculate_";
			if (takesSampler && DynamicLLVM::LLVMGetNumOperands(inst) > 2) {
				auto sampler = DynamicLLVM::LLVMGetOperand(inst, 1);
				if (DynamicLLVM::LLVMIsALoadInst(sampler) && !loadedArray(sampler)) {
					heapSamplerLoads.insert(sampler);
					if (callName.find("_compare_") != callName.npos) {
						heapComparisonSamplers.insert(sampler);
					}
				}
			}
		}
	}
	for (auto sampler: heapComparisonSamplers) {
		// a sampler is fetched once per load, and the load decides which of the heap's two sampler views it reads
		for (auto use = DynamicLLVM::LLVMGetFirstUse(sampler); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
			auto user = DynamicLLVM::LLVMGetUser(use);
			size_t userNameLength = 0;
			auto userCallee = DynamicLLVM::LLVMGetInstructionOpcode(user) == LLVMCall ? DynamicLLVM::LLVMGetCalledValue(user) : nullptr;
			auto userName = userCallee ? DynamicLLVM::LLVMGetValueName2(userCallee, &userNameLength) : nullptr;
			if (!userName || std::string_view(userName, userNameLength).find("_compare_") == std::string_view::npos) {
				throw ImpossibleResultID("a sampler from an argument buffer is used both with and without a depth comparison");
			}
		}
	}
	// the heap's variable of the elements of `elementType` at `binding`, an array of `count` of them
	auto heapVariable = [&](SPIRV::ResultID elementType, ResourceHeapBinding binding, uint32_t count) {
		auto key = std::make_pair(elementType, binding);
		auto found = heapVariables.find(key);
		if (found != heapVariables.end()) {
			return found->second;
		}
		// an array of opaque objects has no layout
		SPIRV::Type arrayType(SPIRV::Type::ArrayTag {}, elementType, count, 8 * count, 8);
		arrayType.layoutFree = true;
		auto arrayTypeID = builder.declareType(arrayType);
		auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, arrayTypeID, 8));
		auto variable = builder.addGlobalVariable(pointerType, SPIRV::StorageClass::UniformConstant);
		builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::DescriptorSet, { resourceHeapSet } });
		builder.addDecoration(variable, SPIRV::Decoration { SPIRV::DecorationType::Binding, { static_cast<uint32_t>(binding) } });
		builder.referenceGlobalVariable(variable);
		builder.setResultType(variable, pointerType);
		funcInfo.usesResourceHeap = true;
		heapVariables.emplace(key, variable);
		return variable;
	};
	// the pointer to the element of the heap that the ID loaded by `load` names, in the heap's variable of elements of `elementType`
	auto heapElement = [&](LLVMValueRef load, SPIRV::ResultID elementType, ResourceHeapBinding binding, uint32_t count) {
		auto index = heapIndices.find(load);
		if (index == heapIndices.end()) {
			throw ImpossibleResultID("a texture or sampler from an argument buffer is used before it is loaded");
		}
		bool storage = binding == ResourceHeapBinding::StorageImages;
		builder.requireCapability(storage ? SPIRV::Capability::StorageImageArrayDynamicIndexing : SPIRV::Capability::SampledImageArrayDynamicIndexing);
		builder.requireCapability(SPIRV::Capability::ShaderNonUniform);
		builder.requireCapability(storage ? SPIRV::Capability::StorageImageArrayNonUniformIndexing : SPIRV::Capability::SampledImageArrayNonUniformIndexing);
		auto variable = heapVariable(elementType, binding, count);
		auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, elementType, 8));
		auto element = builder.encodeAccessChain(pointerType, variable, { index->second });
		builder.setResultType(element, pointerType);
		// the ID is data the invocations read, which need not be the same in all of them
		builder.addDecoration(element, SPIRV::Decoration { SPIRV::DecorationType::NonUniform, {} });
		nonUniformHeapPointers.insert(element);
		return element;
	};

	// The elements loaded from arrays of textures and samplers: the pointer to the element, which stands for the value as
	// the variable does for an argument that is no array, or the array's variable for a texture that is bound as an
	// image per level, whose images start at `index` * storageLevelArraySize.
	struct ArrayElement {
		size_t binding = 0;
		SPIRV::ResultID index = SPIRV::ResultIDInvalid;
		std::optional<uint32_t> constantIndex;
	};
	std::unordered_map<LLVMValueRef, ArrayElement> arrayElements;
	auto loadArrayElement = [&](LLVMValueRef load, const ResourceArray& array) {
		ArrayElement element;
		element.binding = array.binding;
		element.index = arrayElementIndex(builder, DynamicLLVM::LLVMGetOperand(load, 0), array.length, element.constantIndex);
		arrayElements[load] = element;
		const auto& binding = funcInfo.bindings[array.binding];
		if (binding.arraySize > 1) {
			return array.variable;
		}
		auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::UniformConstant, array.elementType, 8));
		auto pointer = builder.encodeAccessChain(pointerType, array.variable, { element.index });
		builder.setResultType(pointer, pointerType);
		if (binding.type == BindingType::Texture) {
			textureBindingOfVariable[pointer] = array.binding;
		}
		if (!element.constantIndex) {
			bool storage = binding.type == BindingType::Texture && (binding.textureAccessType == TextureAccessType::Write || binding.textureAccessType == TextureAccessType::ReadWrite);
			builder.requireCapability(storage ? SPIRV::Capability::StorageImageArrayDynamicIndexing : SPIRV::Capability::SampledImageArrayDynamicIndexing);
			builder.requireCapability(SPIRV::Capability::ShaderNonUniform);
			builder.requireCapability(storage ? SPIRV::Capability::StorageImageArrayNonUniformIndexing : SPIRV::Capability::SampledImageArrayNonUniformIndexing);
			// the index need not be the same in all invocations
			builder.addDecoration(pointer, SPIRV::Decoration { SPIRV::DecorationType::NonUniform, {} });
			nonUniformHeapPointers.insert(pointer);
		}
		return pointer;
	};

	// Whether the texture bound to the texture argument `texture` is an sRGB one that is written through a UNORM view: its
	// bit in the per-draw texture flags (see FunctionInfo::textureFlags), which are declared here on their first use.
	// Each render stage has its own range. ResultIDInvalid for a texture that is not an
	// argument (one from the resource heap), which has no bit.
	SPIRV::ResultID textureFlagsVar = SPIRV::ResultIDInvalid;
	auto srgbWriteFlag = [&](LLVMValueRef value, SPIRV::ResultID texture) {
		auto binding = textureBindingOfVariable.find(texture);
		if (binding == textureBindingOfVariable.end() || funcInfo.bindings[binding->second].index + funcInfo.bindings[binding->second].arrayLength > 128) {
			return SPIRV::ResultIDInvalid;
		}
		auto element = arrayElements.find(value);
		const bool chosenAtRunTime = element != arrayElements.end() && !element->second.constantIndex;
		const auto index = static_cast<uint32_t>(funcInfo.bindings[binding->second].index) + (element != arrayElements.end() ? element->second.constantIndex.value_or(0) : 0);
		auto u32 = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
		if (textureFlagsVar == SPIRV::ResultIDInvalid) {
			textureFlagsVar = pushConstantBlock();
			funcInfo.textureFlags = FunctionInfo::TextureFlags { textureMaskOffset, 2 * textureMaskSize,
				textureMaskOffset, textureMaskOffset + textureMaskSize };
		}
		auto maskPointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::PushConstant, u32, 8));
		auto wordIndex = builder.declareConstantScalar<uint32_t>(index / 32);
		auto mask = builder.declareConstantScalar<uint32_t>(1u << (index % 32));
		if (chosenAtRunTime) {
			auto textureIndex = builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32, element->second.index, builder.declareConstantScalar<uint32_t>(index));
			wordIndex = builder.encodeArithBinop(SPIRV::Opcode::ShiftRightLogical, u32, textureIndex, builder.declareConstantScalar<uint32_t>(5));
			mask = builder.encodeArithBinop(SPIRV::Opcode::ShiftLeftLogical, u32, builder.declareConstantScalar<uint32_t>(1),
				builder.encodeArithBinop(SPIRV::Opcode::BitwiseAnd, u32, textureIndex, builder.declareConstantScalar<uint32_t>(31)));
		}
		auto word = builder.encodeLoad(u32, builder.encodeAccessChain(maskPointerType, textureFlagsVar,
			{ builder.declareConstantScalar<uint32_t>(1), wordIndex }));
		auto bit = builder.encodeArithBinop(SPIRV::Opcode::BitwiseAnd, u32, word, mask);
		return builder.encodeOp(SPIRV::Opcode::INotEqual, builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {})), { bit, builder.declareConstantScalar<uint32_t>(0) });
	};

	// A kernel without a threadgroup barrier skips every thread beyond the grid size it is dispatched over, which
	// only differs from the grid of whole threadgroups when the application dispatches threads (Metal's
	// dispatchThreads:) over a grid that is not a multiple of the threadgroup size. The check is the first
	// thing the function does, so the entry block of the AIR function gets a label of its own after it.
	const bool masksGrid = funcInfo.type == FunctionType::Kernel && !hasWorkgroupBarrier(_function);
	if (funcInfo.fragmentImageblock) {
		// Ordered fragment imageblock storage is deliberately unavailable. Keep a valid entry point so the Metal API
		// can name the unsupported feature at pipeline creation, but no executable approximation of it.
		builder.encodeReturn();
		builder.endFunction();
		return;
	}

	const bool meshStage = funcInfo.type == FunctionType::Object || funcInfo.type == FunctionType::Mesh;
	const auto meshExitLabel = meshStage ? builder.reserveResultID() : SPIRV::ResultIDInvalid;

	// assign an ID to each block
	bool isFirst = true;
	for (LLVMBasicBlockRef bb = DynamicLLVM::LLVMGetFirstBasicBlock(_function); bb != nullptr; bb = DynamicLLVM::LLVMGetNextBasicBlock(bb)) {
		if (isFirst && !masksGrid) {
			isFirst = false;

			// assign the existing ID
			builder.associateExistingResultID(firstLabelID, reinterpret_cast<uintptr_t>(bb));
		} else {
			isFirst = false;
			// assign a new ID
			builder.associateResultID(reinterpret_cast<uintptr_t>(bb));
		}
	}

	//
	// analyze CFG structures
	//
	// SPIR-V's structured control flow needs every conditional branch to name the block its paths merge
	// at (OpSelectionMerge), every loop header to name its merge and continue blocks (OpLoopMerge), and
	// no block to be the merge block of two constructs. The passes run on the module beforehand leave a
	// structurized CFG; recover those blocks from its dominator and post-dominator sets.
	//

	enum class CFGType {
		None = 0,
		Selection,
		Loop,
	};

	struct CFGInfo {
		CFGType type = CFGType::None;
		SPIRV::ResultID mergeBlock = SPIRV::ResultIDInvalid;
		SPIRV::ResultID continueBlock = SPIRV::ResultIDInvalid;
	};

	std::unordered_map<SPIRV::ResultID, CFGInfo> cfgInfos;

	std::vector<LLVMBasicBlockRef> blocks;
	std::unordered_map<LLVMBasicBlockRef, size_t> blockToIdx;
	for (LLVMBasicBlockRef bb = DynamicLLVM::LLVMGetFirstBasicBlock(_function); bb != nullptr; bb = DynamicLLVM::LLVMGetNextBasicBlock(bb)) {
		blockToIdx[bb] = blocks.size();
		blocks.push_back(bb);
	}
	const size_t blockCount = blocks.size();
	BlockSet allBlocks(blockCount);
	for (size_t i = 0; i < blockCount; ++i) {
		allBlocks.insert(i);
	}

	auto successorsOf = [](LLVMBasicBlockRef bb) {
		auto terminator = DynamicLLVM::LLVMGetLastInstruction(bb);
		std::vector<LLVMBasicBlockRef> successors(DynamicLLVM::LLVMGetNumSuccessors(terminator));
		for (unsigned i = 0; i < successors.size(); ++i) {
			successors[i] = DynamicLLVM::LLVMGetSuccessor(terminator, i);
		}
		return successors;
	};

	auto blockID = [&](LLVMBasicBlockRef bb) {
		return builder.lookupResultID(reinterpret_cast<uintptr_t>(bb));
	};

	auto isConditionalBranch = [](LLVMValueRef terminator) {
		return IRIDIUM_IS_BR(DynamicLLVM::LLVMGetInstructionOpcode(terminator)) && DynamicLLVM::LLVMIsConditional(terminator);
	};

	// The post-dominators (successors as neighbours) or dominators (predecessors) of the blocks of `universe`.
	auto solve = [&](const BlockSet& universe, auto&& neighboursOf, auto&& isRoot) {
		std::vector<std::vector<size_t>> neighbours(blockCount);
		std::vector<bool> roots(blockCount, false);
		for (size_t i = 0; i < blockCount; ++i) {
			if (!universe.count(i)) {
				continue;
			}
			roots[i] = isRoot(blocks[i]);
			if (!roots[i]) {
				for (auto neighbour: neighboursOf(blocks[i])) {
					neighbours[i].push_back(blockToIdx[neighbour]);
				}
			}
		}
		return solveBlockSets(blockCount, universe, neighbours, roots);
	};

	// The nearest of `candidates` that satisfies `accept`: the one whose own set is largest.
	auto nearest = [&](const BlockSet& candidates, const std::vector<BlockSet>& sets, auto&& accept) {
		LLVMBasicBlockRef result = nullptr;
		size_t resultSize = 0;
		for (size_t i = 0; i < blockCount; ++i) {
			if (!candidates.count(i) || !accept(blocks[i])) {
				continue;
			}
			size_t size = sets[i].size();
			if (!result || size > resultSize) {
				result = blocks[i];
				resultSize = size;
			}
		}
		return result;
	};

	// The blocks that call discard_fragment: their SPIR-V block ends there (OpKill), so it branches nowhere, and the
	// phis of their successors have no operand for them.
	std::unordered_set<LLVMBasicBlockRef> discardingBlocks;
	for (auto bb: blocks) {
		for (auto inst = DynamicLLVM::LLVMGetFirstInstruction(bb); inst; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) != LLVMCall) {
				continue;
			}
			size_t length = 0;
			auto callee = DynamicLLVM::LLVMGetValueName2(DynamicLLVM::LLVMGetCalledValue(inst), &length);
			if (!ordered && callee && std::string_view(callee, length) == "air.discard_fragment") {
				discardingBlocks.insert(bb);
				break;
			}
		}
	}

	std::unordered_map<LLVMBasicBlockRef, std::vector<LLVMBasicBlockRef>> predecessors;
	for (auto bb: blocks) {
		for (auto successor: successorsOf(bb)) {
			predecessors[successor].push_back(bb);
		}
	}

	auto postDominators = solve(allBlocks, successorsOf, [&](LLVMBasicBlockRef bb) { return successorsOf(bb).empty(); });
	auto dominators = solve(allBlocks, [&](LLVMBasicBlockRef bb) { return predecessors[bb]; }, [&](LLVMBasicBlockRef bb) { return bb == blocks.front(); });

	// a selection merges at its immediate post-dominator
	for (size_t i = 0; i < blockCount; ++i) {
		auto bb = blocks[i];
		if (!isConditionalBranch(DynamicLLVM::LLVMGetLastInstruction(bb))) {
			continue;
		}
		auto merge = nearest(postDominators[i], postDominators, [&](LLVMBasicBlockRef candidate) { return candidate != bb; });
		if (merge) {
			cfgInfos[blockID(bb)] = CFGInfo { CFGType::Selection, blockID(merge) };
		} else if (meshStage) {
			// Object and mesh invocations converge here before their required uniform terminal operation.
			cfgInfos[blockID(bb)] = CFGInfo { CFGType::Selection, meshExitLabel };
		}
	}

	// A back edge (latch -> header, where the header dominates the latch) makes a loop. Its merge is the
	// header's nearest post-dominator outside the loop. The latch's branch moves into a new continue block,
	// because the continue target has to be a block of its own that only branches back to the header.
	std::unordered_map<LLVMBasicBlockRef, SPIRV::ResultID> continueBlocks;
	// A loop header whose branch is a selection within the loop cannot also declare it (it declares the
	// loop), so it branches to a new block that does: header -> {that block, the selection's merge}.
	std::unordered_map<LLVMBasicBlockRef, std::pair<SPIRV::ResultID, SPIRV::ResultID>> headerSelections;

	for (size_t latchIdx = 0; latchIdx < blockCount; ++latchIdx) {
		auto latch = blocks[latchIdx];
		for (auto header: successorsOf(latch)) {
			size_t headerIdx = blockToIdx[header];
			if (!dominators[latchIdx].count(headerIdx)) {
				continue;
			}

			BlockSet loop(blockCount);
			loop.insert(headerIdx);
			loop.insert(latchIdx);
			std::vector<LLVMBasicBlockRef> pending;
			if (latch != header) {
				pending.push_back(latch);
			}
			while (!pending.empty()) {
				auto block = pending.back();
				pending.pop_back();
				for (auto predecessor: predecessors[block]) {
					size_t predecessorIdx = blockToIdx[predecessor];
					if (!loop.count(predecessorIdx)) {
						loop.insert(predecessorIdx);
						if (predecessor != header) {
							pending.push_back(predecessor);
						}
					}
				}
			}

			auto merge = nearest(postDominators[headerIdx], postDominators, [&](LLVMBasicBlockRef candidate) { return !loop.count(blockToIdx[candidate]); });
			if (!merge) {
				throw ImpossibleResultID("loop has no merge block");
			}

			auto headerID = blockID(header);
			auto existing = cfgInfos.find(headerID);
			if (existing != cfgInfos.end() && existing->second.type == CFGType::Loop) {
				throw ImpossibleResultID("loop has more than one back edge");
			}

			auto continueID = builder.reserveResultID();
			continueBlocks[latch] = continueID;
			cfgInfos[headerID] = CFGInfo { CFGType::Loop, blockID(merge), continueID };

			// Within the loop, paths that leave it or go back to the header end the enclosing construct,
			// so they do not count when finding where a selection inside the loop merges. Post-dominators
			// over the loop body, with the latch as its only exit, give those merges.
			auto loopSuccessors = [&](LLVMBasicBlockRef bb) {
				std::vector<LLVMBasicBlockRef> result;
				for (auto successor: successorsOf(bb)) {
					if (loop.count(blockToIdx[successor]) && successor != header) {
						result.push_back(successor);
					}
				}
				return result;
			};
			auto local = solve(loop, loopSuccessors, [&](LLVMBasicBlockRef bb) { return bb == latch; });
			auto innerMerge = [&](LLVMBasicBlockRef block) {
				return nearest(local[blockToIdx[block]], local, [&](LLVMBasicBlockRef candidate) {
					return candidate != block && candidate != header && local[blockToIdx[candidate]] != loop;
				});
			};

			auto headerTerminator = DynamicLLVM::LLVMGetLastInstruction(header);
			if (header != latch && isConditionalBranch(headerTerminator) &&
				loop.count(blockToIdx[DynamicLLVM::LLVMGetSuccessor(headerTerminator, 0)]) && loop.count(blockToIdx[DynamicLLVM::LLVMGetSuccessor(headerTerminator, 1)])) {
				auto merge = innerMerge(header);
				if (!merge) {
					throw ImpossibleResultID("selection in a loop header has no merge block");
				}
				headerSelections[header] = { builder.reserveResultID(), blockID(merge) };
			}

			for (size_t idx = 0; idx < blockCount; ++idx) {
				if (!loop.count(idx)) {
					continue;
				}
				auto block = blocks[idx];
				auto found = cfgInfos.find(blockID(block));
				if (found == cfgInfos.end() || found->second.type != CFGType::Selection) {
					continue;
				}
				if (block == latch) {
					// the latch's conditional branch continues or leaves the loop; that needs no selection
					cfgInfos.erase(found);
					continue;
				}
				if (auto merge = innerMerge(block)) {
					found->second.mergeBlock = blockID(merge);
				}
			}
		}
	}

	// Two constructs cannot share a merge block. When a selection's merge is already taken (it leaves an
	// enclosing construct), give it a new merge block that is never reached instead. Outer constructs,
	// whose headers have fewer dominators, keep the real block.
	std::vector<SPIRV::ResultID> unreachableMerges;
	{
		std::set<SPIRV::ResultID> claimedMerges;
		auto headers = blocks;
		std::stable_sort(headers.begin(), headers.end(), [&](LLVMBasicBlockRef a, LLVMBasicBlockRef b) {
			return dominators[blockToIdx[a]].size() < dominators[blockToIdx[b]].size();
		});
		for (auto bb: headers) {
			auto found = cfgInfos.find(blockID(bb));
			if (found == cfgInfos.end()) {
				continue;
			}
			if (!claimedMerges.insert(found->second.mergeBlock).second) {
				auto id = builder.reserveResultID();
				found->second.mergeBlock = id;
				unreachableMerges.push_back(id);
			}
		}
	}

	// SPIR-V requires a value's definition to come before its uses in block order (except through PHIs),
	// and AIR's block order need not have that property, so emit the blocks in reverse post-order.
	{
		std::set<LLVMBasicBlockRef> visited;
		std::vector<LLVMBasicBlockRef> postOrder;
		std::vector<std::pair<LLVMBasicBlockRef, size_t>> stack { { blocks.front(), 0 } };
		visited.insert(blocks.front());
		while (!stack.empty()) {
			auto& [block, next] = stack.back();
			auto successors = successorsOf(block);
			if (next < successors.size()) {
				auto successor = successors[next++];
				if (visited.insert(successor).second) {
					stack.push_back({ successor, 0 });
				}
			} else {
				postOrder.push_back(block);
				stack.pop_back();
			}
		}
		std::vector<LLVMBasicBlockRef> ordered(postOrder.rbegin(), postOrder.rend());
		for (auto bb: blocks) {
			if (!visited.count(bb)) {
				ordered.push_back(bb);
			}
		}
		blocks = std::move(ordered);
	}

	std::vector<std::pair<LLVMValueRef, SPIRV::ResultID>> pointerPhiOperands;

	// A PHI's value can be used across a back edge, before the PHI itself is emitted, so give every PHI
	// its result ID up front.
	for (auto bb: blocks) {
		for (LLVMValueRef inst = DynamicLLVM::LLVMGetFirstInstruction(bb); inst != nullptr; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			if (DynamicLLVM::LLVMGetInstructionOpcode(inst) == LLVMPHI) {
				auto id = builder.associateResultID(reinterpret_cast<uintptr_t>(inst));
				auto type = DynamicLLVM::LLVMTypeOf(inst);
				// Physical pointers have a common representation independent of the access type.
				// Verify the incoming storage classes after translating forward definitions.
				bool pointer = DynamicLLVM::LLVMGetTypeKind(type) == LLVMPointerTypeKind;
				builder.setResultType(id, llvmTypeToSPIRVType(builder, type, pointer));
			}
		}
	}

	//
	// translate instructions
	//
	isFirst = true;
	for (auto bb: blocks) {
		const bool entryBlock = isFirst;
		if (isFirst) {
			isFirst = false;

			// we already have a label inserted
			if (masksGrid) {
				std::array<uint32_t, 3> ids;
				for (uint32_t i = 0; i < 3; ++i) {
					ids[i] = firstGridSizeSpecializationID + i;
				}
				funcInfo.gridSizeSpecializationIDs = ids;

				// every component of the thread's position in the grid is below the grid size, which keeps
				// every thread until a dispatch sets it
				auto boolType = builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {}));
				auto position = builder.encodeLoad(uvec3Type, globalInvocationIdVar);
				SPIRV::ResultID inside = SPIRV::ResultIDInvalid;
				for (uint32_t i = 0; i < 3; ++i) {
					auto component = builder.encodeCompositeExtract(u32Type, position, { i });
					auto below = builder.encodeOp(SPIRV::Opcode::ULessThan, boolType, { component, builder.declareConstantScalar<uint32_t>(UINT32_MAX, ids[i]) });
					inside = inside == SPIRV::ResultIDInvalid ? below : builder.encodeOp(SPIRV::Opcode::LogicalAnd, boolType, { inside, below });
				}
				auto leave = builder.reserveResultID();
				auto stay = builder.lookupResultID(reinterpret_cast<uintptr_t>(bb));
				builder.encodeSelectionMerge(stay);
				builder.encodeBranchConditional(inside, stay, leave);
				builder.insertLabel(leave);
				builder.encodeReturn();
				builder.insertLabel(stay);
			}
		} else {
			// insert a new label
			builder.insertLabel(builder.lookupResultID(reinterpret_cast<uintptr_t>(bb)));
		}

		if (entryBlock) {
			defineNullAddresses(builder, blocks, initializerInstructions);
		}

		// set once an instruction ends the SPIR-V block (OpKill); the rest of the AIR block is dead
		bool blockTerminated = false;

		std::vector<LLVMValueRef> blockInstructions;
		if (entryBlock) {
			blockInstructions = initializerInstructions;
		}
		for (LLVMValueRef inst = DynamicLLVM::LLVMGetFirstInstruction(bb); inst != nullptr; inst = DynamicLLVM::LLVMGetNextInstruction(inst)) {
			blockInstructions.push_back(inst);
		}

		for (LLVMValueRef inst: blockInstructions) {
			TranslationBudget::currentStep("AIR lowering");
			if (blockTerminated) {
				break;
			}
			auto opcode = DynamicLLVM::LLVMGetInstructionOpcode(inst);

			switch (opcode) {
				case LLVMPtrToInt: {
					auto source = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto pointer = llvmValueToResultID(builder, source);
					auto sourceType = builder.reverseLookupType(builder.lookupResultType(pointer));
					if (!sourceType || sourceType->backingType != SPIRV::Type::BackingType::Pointer ||
						sourceType->pointerStorageClass != SPIRV::StorageClass::PhysicalStorageBuffer) {
						throw ImpossibleResultID("ptrtoint requires a physical buffer address");
					}

					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					if (DynamicLLVM::LLVMGetTypeKind(targetType) != LLVMIntegerTypeKind) {
						throw ImpossibleResultID("ptrtoint requires a scalar integer result");
					}
					auto type = llvmTypeToSPIRVType(builder, targetType);
					// PhysicalStorageBuffer64 requires a 64-bit conversion result.
					auto bits = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, false));
					auto address = builder.encodeConvertPtrToU(bits, pointer);
					SPIRV::ResultID result;
					if (isLLVMBoolean(targetType)) {
						// AIR's i1 keeps the low bit, while SPIR-V represents i1 as a boolean.
						auto low = builder.encodeOp(SPIRV::Opcode::BitwiseAnd, bits, { address, integerConstantOfType(builder, bits, 1) });
						result = builder.encodeOp(SPIRV::Opcode::INotEqual, type, { low, integerConstantOfType(builder, bits, 0) });
					} else if (DynamicLLVM::LLVMGetIntTypeWidth(targetType) == 64) {
						result = builder.encodeBitcast(type, address);
					} else {
						result = encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, type, { address });
					}
					builder.associateExistingResultID(result, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(result, type);
				} break;

				case LLVMIntToPtr: {
					// an integer made into a device or constant address is a physical pointer, see physicalPointerType
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto addressSpace = DynamicLLVM::LLVMGetTypeKind(targetType) == LLVMPointerTypeKind ? DynamicLLVM::LLVMGetPointerAddressSpace(targetType) : 0;
					if (addressSpace != 1 && addressSpace != 2) {
						throw ImpossibleResultID("inttoptr to address space " + std::to_string(addressSpace) + " is unsupported: only device and constant addresses are numbers");
					}
					auto source = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto sourceType = DynamicLLVM::LLVMTypeOf(source);
					if (DynamicLLVM::LLVMGetTypeKind(sourceType) != LLVMIntegerTypeKind || isLLVMBoolean(sourceType)) {
						throw ImpossibleResultID("inttoptr requires a scalar integer operand");
					}
					auto argument = llvmValueToResultID(builder, source);
					auto bits = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, false));
					// PhysicalStorageBuffer64 converts from a 64-bit integer; a narrower one is zero-extended, as LLVM does
					auto address = DynamicLLVM::LLVMGetIntTypeWidth(sourceType) == 64
						? argument
						: encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, bits, { argument });
					auto type = physicalPointerType(builder);
					auto result = builder.encodeConvertUToPtr(type, address);
					builder.associateExistingResultID(result, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(result, type);
				} break;

				case LLVMZExt: {
					auto source = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);
					auto argument = llvmValueToResultID(builder, source);
					auto sourceTypeInst = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(source)));
					auto sourceComponent = sourceTypeInst.backingType == SPIRV::Type::BackingType::Vector ? *builder.reverseLookupType(sourceTypeInst.targetType) : sourceTypeInst;

					// AIR's i1 is a SPIR-V boolean, which OpUConvert does not take
					auto resID = sourceComponent.backingType == SPIRV::Type::BackingType::Boolean
						? builder.encodeOp(SPIRV::Opcode::Select, type, { argument, integerConstantOfType(builder, type, 1), integerConstantOfType(builder, type, 0) })
						: encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, type, { argument });

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMTrunc: {
					auto source = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst));
					auto argument = llvmValueToResultID(builder, source);
					auto typeInst = *builder.reverseLookupType(type);
					auto component = typeInst.backingType == SPIRV::Type::BackingType::Vector ? *builder.reverseLookupType(typeInst.targetType) : typeInst;

					SPIRV::ResultID resID;
					if (component.backingType == SPIRV::Type::BackingType::Boolean) {
						// i1 is a SPIR-V boolean, which OpUConvert cannot produce: test the low bit
						auto sourceType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(source));
						auto low = builder.encodeOp(SPIRV::Opcode::BitwiseAnd, sourceType, { argument, integerConstantOfType(builder, sourceType, 1) });
						resID = builder.encodeOp(SPIRV::Opcode::INotEqual, type, { low, integerConstantOfType(builder, sourceType, 0) });
					} else {
						resID = encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, type, { argument });
					}

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMSExt:
				case LLVMFPExt:
				case LLVMFPToSI:
				case LLVMFPToUI:
				case LLVMSIToFP:
				case LLVMUIToFP: {
					auto source = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto argument = llvmValueToResultID(builder, source);
					auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst));
					SPIRV::ResultID resID = SPIRV::ResultIDInvalid;
					// AIR's i1 is a SPIR-V boolean, which OpSConvert, OpConvertSToF and OpConvertUToF do not take
					bool fromBoolean = isLLVMBoolean(DynamicLLVM::LLVMTypeOf(source));
					auto selectBoolean = [&](SPIRV::ResultID ifTrue, SPIRV::ResultID ifFalse) {
						return builder.encodeOp(SPIRV::Opcode::Select, type, { argument, ifTrue, ifFalse });
					};

					switch (opcode) {
						case LLVMSExt:
							resID = fromBoolean
								? selectBoolean(integerConstantOfType(builder, type, -1), integerConstantOfType(builder, type, 0))
								: builder.encodeOp(SPIRV::Opcode::SConvert, type, { argument });
							break;
						case LLVMFPExt: resID = builder.encodeFConvert(type, argument); break;
						case LLVMFPToSI:
						case LLVMFPToUI: {
							bool isSigned = opcode == LLVMFPToSI;
							auto convert = isSigned ? SPIRV::Opcode::ConvertFToS : SPIRV::Opcode::ConvertFToU;
							if (!isLLVMBoolean(DynamicLLVM::LLVMTypeOf(inst))) {
								resID = isSigned ? builder.encodeOp(convert, type, { argument }) : encodeUnsignedResultOp(builder, convert, type, { argument });
								break;
							}
							// i1 is a SPIR-V boolean, which the conversions cannot produce. Truncate to a word first, since
							// LLVM turns 0.5 into 0, then test it for non-zero.
							auto typeInst = *builder.reverseLookupType(type);
							auto word = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, isSigned));
							auto wordType = typeInst.backingType == SPIRV::Type::BackingType::Vector ? builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, typeInst.entryCount, word)) : word;
							resID = builder.encodeOp(SPIRV::Opcode::INotEqual, type, { builder.encodeOp(convert, wordType, { argument }), integerConstantOfType(builder, wordType, 0) });
						} break;
						case LLVMSIToFP:
							resID = fromBoolean
								? selectBoolean(floatConstantOfType(builder, type, -1), floatConstantOfType(builder, type, 0))
								: builder.encodeOp(SPIRV::Opcode::ConvertSToF, type, { argument });
							break;
						case LLVMUIToFP: {
							if (fromBoolean) {
								resID = selectBoolean(floatConstantOfType(builder, type, 1), floatConstantOfType(builder, type, 0));
								break;
							}
							auto unsignedType = integerTypeWithSign(builder, llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(source)), false);
							resID = builder.encodeOp(SPIRV::Opcode::ConvertUToF, type, { builder.encodeBitcast(unsignedType, argument) });
						} break;
						default: break;
					}

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMFreeze: {
					// A literal undef or poison is OpUndef, which may differ at every use, so freezing one gives
					// zero (a pointer is refused). Other operands are used as they are, so a value that is only
					// partly or sometimes undefined (a phi with an undef input) stays that way.
					auto operand = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto operandKind = DynamicLLVM::LLVMGetValueKind(operand);
					SPIRV::ResultID resID;
					if (operandKind == LLVMUndefValueValueKind || operandKind == LLVMPoisonValueValueKind) {
						if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(operand)) == LLVMPointerTypeKind) {
							throw ImpossibleResultID("freeze of an undefined pointer");
						}
						resID = builder.declareNullValue(llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst)));
					} else {
						resID = llvmValueToResultID(builder, operand);
					}
					// constants have no recorded type, which users of an instruction's result look up
					if (builder.lookupResultType(resID) == SPIRV::ResultIDInvalid) {
						builder.setResultType(resID, llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst)));
					}
					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
				} break;

				case LLVMAlloca: {
					// a local variable that the passes run on the module could not turn into SSA values
					auto count = DynamicLLVM::LLVMGetOperand(inst, 0);
					if (!DynamicLLVM::LLVMIsAConstantInt(count) || DynamicLLVM::LLVMConstIntGetZExtValue(count) != 1) {
						throw ImpossibleResultID("alloca of a dynamic or multiple-element size");
					}
					LayoutFreeScope layoutFree(true);
					// a device or constant address kept in the variable is a physical pointer, see physicalPointerType
					auto valueType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetAllocatedType(inst), true);
					auto pointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Function, valueType, 8));
					auto resID = builder.addFunctionVariable(pointerType);
					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
				} break;

				// TODO: look into using physical addressing instead of logical addressing, which should simplify the translation process
				//       (since i *think* that's the same addressing mode used by Metal code)

				case LLVMGetElementPtr: {
					// the address of an element of an array of textures or samplers, see loadArrayElement
					if (auto array = argumentPointedInto(inst); array && resourceArrays.count(array)) {
						break;
					}
					// Metal declares packed_T3 elements as 3 * sizeof(T) bytes, while a 3-lane vector,
					// alone or inside an array or struct, covers its allocation size. Which one such a GEP
					// means is unknown (reinterpreting packed_float3* as float3* also produces it), so
					// refuse to guess. Bases reached through another GEP, phi or select are not seen.
					auto packed = _packed3Buffers.find(DynamicLLVM::LLVMGetOperand(inst, 0));
					auto first = DynamicLLVM::LLVMGetNumOperands(inst) > 1 ? DynamicLLVM::LLVMGetOperand(inst, 1) : nullptr;
					if (packed != _packed3Buffers.end() && first) {
						auto sourceType = DynamicLLVM::LLVMGetGEPSourceElementType(inst);
						bool firstIsZero = DynamicLLVM::LLVMIsAConstantInt(first) && DynamicLLVM::LLVMConstIntGetZExtValue(first) == 0;
						// stepping within the first element of a 3-lane vector is unambiguous
						auto vector = isThreeLaneVector(sourceType) && firstIsZero ? nullptr : threeLaneVectorIn(sourceType);
						if (vector) {
							auto layout = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, vector));
							throw ImpossibleResultID(packed->second + " is indexed through a 3-lane vector (" + std::to_string(allocationSize(layout)) +
								"-byte stride); refusing to guess which layout is meant, please report this module");
						}
					}
					llvmGEPToResultID(builder, inst);
				} break;

				case LLVMLoad: {
					if (auto array = loadedArray(inst)) {
						if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(inst)) != LLVMPointerTypeKind) {
							throw ImpossibleResultID("an array of textures or samplers is read as data");
						}
						builder.associateExistingResultID(loadArrayElement(inst, resourceArrays.at(array)), reinterpret_cast<uintptr_t>(inst));
						break;
					}
					auto alignment = DynamicLLVM::LLVMGetAlignment(inst);
					auto ptr = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto op = llvmValueToResultID(builder, ptr);

					// a texture or sampler member of an argument buffer: its ID, which names its element of the heap
					if (heapTextureLoads.count(inst) || heapSamplerLoads.count(inst)) {
						if (heapTextureLoads.count(inst) && heapSamplerLoads.count(inst)) {
							throw ImpossibleResultID("a value from an argument buffer is used both as a texture and as a sampler");
						}
						auto memberType = builder.reverseLookupType(builder.lookupResultType(op));
						if (!memberType || memberType->backingType != SPIRV::Type::BackingType::Pointer || memberType->pointerStorageClass != SPIRV::StorageClass::PhysicalStorageBuffer) {
							throw ImpossibleResultID("a texture or sampler is loaded from memory other than a buffer's");
						}
						auto u64Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, false));
						auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
						auto idPointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::PhysicalStorageBuffer, u64Type, 8));
						auto idPointer = builder.encodeBitcast(idPointerType, op);
						builder.setResultType(idPointer, idPointerType);
						auto id = builder.encodeLoad(u64Type, idPointer, addressAlignment(alignment));
						// the element is kept inside the heap whatever the member holds
						uint32_t count = heapTextureLoads.count(inst) ? resourceHeapTextureCount : resourceHeapSamplerCount;
						auto index = builder.encodeArithBinop(SPIRV::Opcode::BitwiseAnd, u32Type, builder.encodeUConvert(u32Type, id), builder.declareConstantScalar<uint32_t>(count - 1));
						heapIndices[inst] = index;
						builder.associateExistingResultID(index, reinterpret_cast<uintptr_t>(inst));
						builder.setResultType(index, u32Type);
						break;
					}
					// A pointer operand's recorded type is what carries the storage
					// class the re-type below copies, and it does not miss on any
					// AIR in the corpus: every producer of a pointer calls
					// setResultType (a parameter's setup load, a getelementptr, a
					// "bitcast ptr to ptr"), and llvmValueToResultID's constant
					// paths cannot produce one at all. 82 loads and 6 stores across
					// the nine fixtures, no misses. There is also nothing to
					// inherit if it ever did: the zeroed storage an unchecked
					// operator* hands back reads as UniformConstant, a read-only
					// class, which is how a store ends up with "OpStore ... storage
					// class is read-only". Name the operand rather than guess.
					auto maybeOpType = builder.reverseLookupType(builder.lookupResultType(op));
					if (!maybeOpType) {
						throw ImpossibleResultID("load's pointer operand has no recorded result type");
					}
					auto opType = *maybeOpType;
					bool logical = isLogicalStorageClass(opType.pointerStorageClass);
					// an address in device or constant memory, see physicalPointerType
					bool address = opType.pointerStorageClass == SPIRV::StorageClass::PhysicalStorageBuffer
						&& DynamicLLVM::LLVMGetTypeKind(targetType) == LLVMPointerTypeKind;
					// a local variable holds addresses as physical pointers too, see LLVMAlloca; the type is made again below
					auto type = llvmTypeToSPIRVType(builder, targetType, address || logical);
					if (address) {
						alignment = addressAlignment(alignment);
					}

					SPIRV::ResultID reinterpretedVal = SPIRV::ResultIDInvalid;

					if (logical) {
						// A local variable or global constant cannot be re-typed: its pointer has no address
						// to reinterpret, so the load has to read the type the object was declared with.
						LayoutFreeScope layoutFree(true);
						type = llvmTypeToSPIRVType(builder, targetType, true);
						if (type != opType.targetType) {
							auto stepped = descendToFirstElement(builder, op, type);
							if (stepped == op) {
								reinterpretedVal = tryLoadLogicalReinterpreted(builder, op, opType.targetType, type);
								if (reinterpretedVal == SPIRV::ResultIDInvalid) {
									reinterpretedVal = loadLogicalBytes(builder, op, opType.targetType, type);
								}
								if (reinterpretedVal == SPIRV::ResultIDInvalid) {
									throw ImpossibleResultID("load reinterprets a local or constant object");
								}
							} else {
								op = stepped;
							}
						}
						alignment = 0;
					} else {
						// AIR's pointers are opaque, so the operand's pointee says nothing about what is loaded (a
						// device pointer's is always uint, see physicalPointerType). The load's own result type is
						// the one place the intended pointee survives, so re-type the pointer to it.
						auto loadPtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, opType.pointerStorageClass, type, 8));

						if (loadPtrType != builder.lookupResultType(op)) {
							auto casted = builder.encodeBitcast(loadPtrType, op);
							builder.setResultType(casted, loadPtrType);
							op = casted;
						}
					}

					if (!logical && accessedAsWords(builder, type, alignment)) {
						auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
						auto wordsType = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 2, u32Type));
						auto wordsPointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, opType.pointerStorageClass, wordsType, 8));
						auto words = builder.encodeBitcast(wordsPointerType, op);
						builder.setResultType(words, wordsPointerType);
						reinterpretedVal = builder.encodeBitcast(type, builder.encodeLoad(wordsType, words, alignment));
					}

					auto resID = (reinterpretedVal != SPIRV::ResultIDInvalid)
						? reinterpretedVal
						: builder.encodeLoad(type, op, alignment);

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMStore: {
					auto alignment = DynamicLLVM::LLVMGetAlignment(inst);
					auto llval = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto llptr = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto val = llvmValueToResultID(builder, llval);
					auto ptr = llvmValueToResultID(builder, llptr);

					// As for a load, the pointer is re-typed to what is stored through it: the stored value's type,
					// taken from its LLVM type because a constant operand never gets a SPIR-V type recorded. The
					// storage class comes from the operand's recorded type (see the LLVMLoad case).
					auto maybeOpType = builder.reverseLookupType(builder.lookupResultType(ptr));
					if (!maybeOpType) {
						throw ImpossibleResultID("store's pointer operand has no recorded result type");
					}
					auto opType = *maybeOpType;
					bool logical = isLogicalStorageClass(opType.pointerStorageClass);
					bool address = opType.pointerStorageClass == SPIRV::StorageClass::PhysicalStorageBuffer
						&& DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(llval)) == LLVMPointerTypeKind;
					// a local variable holds device and constant addresses as physical pointers too (see LLVMAlloca)
					bool localAddress = logical && DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(llval)) == LLVMPointerTypeKind;
					LayoutFreeScope layoutFree(logical);
					auto valSpirvType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(llval), address || logical);
					if (localAddress && builder.lookupResultType(val) != valSpirvType) {
						// a variable, texture or sampler has no address to keep
						throw ImpossibleResultID("store of a pointer that is not a device or constant address into a local variable");
					}
					auto storePtrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, opType.pointerStorageClass, valSpirvType, 8));
					bool stored = false;
					if (address) {
						alignment = addressAlignment(alignment);
					}
					if (address && builder.lookupResultType(val) != valSpirvType) {
						// a variable, texture or sampler has no address to store
						throw ImpossibleResultID("store of a pointer that is not a device or constant address into device memory");
					}

					if (logical) {
						// see the LLVMLoad case
						if (storePtrType != builder.lookupResultType(ptr)) {
							ptr = descendToFirstElement(builder, ptr, valSpirvType);
							if (storePtrType != builder.lookupResultType(ptr)) {
								if (!tryStoreLogicalReinterpreted(builder, ptr, opType.targetType, opType.pointerStorageClass, val, valSpirvType)) {
									throw ImpossibleResultID("store reinterprets a local object");
								}
								stored = true;
							}
						}
						alignment = 0;
					} else if (storePtrType != builder.lookupResultType(ptr)) {
						auto casted = builder.encodeBitcast(storePtrType, ptr);
						builder.setResultType(casted, storePtrType);
						ptr = casted;
					}

					if (!stored && !logical && accessedAsWords(builder, valSpirvType, alignment)) {
						auto u32Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false));
						auto wordsType = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 2, u32Type));
						auto wordsPointerType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, opType.pointerStorageClass, wordsType, 8));
						auto words = builder.encodeBitcast(wordsPointerType, ptr);
						builder.setResultType(words, wordsPointerType);
						builder.encodeStore(words, builder.encodeBitcast(wordsType, val), alignment);
						stored = true;
					}

					if (!stored)
						builder.encodeStore(ptr, val, alignment);
				} break;

				case LLVMCall: {
					auto target = DynamicLLVM::LLVMGetCalledValue(inst);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);

					size_t len = 0;
					auto rawName = DynamicLLVM::LLVMGetValueName2(target, &len);
					std::string_view name;

					if (rawName) {
						name = std::string_view(rawName, len);
					}

					SPIRV::ResultID resID = SPIRV::ResultIDInvalid;

					if (name.substr(0, 14) == "llvm.lifetime.") {
						// the lifetime markers of local variables carry nothing SPIR-V needs
						break;
					}

					if (name.substr(0, 11) == "llvm.assume") {
						// a promise about values, which the translation has no use for
						break;
					}

					if (name.substr(0, 12) == "llvm.memset.") {
						// (destination, byte, length, volatile)
						auto llDst = DynamicLLVM::LLVMGetOperand(inst, 0);
						auto llByte = DynamicLLVM::LLVMGetOperand(inst, 1);
						auto llLen = DynamicLLVM::LLVMGetOperand(inst, 2);
						if (!DynamicLLVM::LLVMIsAConstantInt(llLen)) {
							throw ImpossibleResultID("Unsupported non-constant llvm.memset length");
						}
						uint64_t bytes = DynamicLLVM::LLVMConstIntGetZExtValue(llLen);
						if (bytes == 0) {
							break;
						}
						bool zero = DynamicLLVM::LLVMIsAConstantInt(llByte) && DynamicLLVM::LLVMConstIntGetZExtValue(llByte) == 0;
						auto kind = DynamicLLVM::LLVMGetEnumAttributeKindForName("align", 5);
						auto attribute = DynamicLLVM::LLVMGetCallSiteEnumAttribute(inst, 1, kind);
						emitMemset(builder, llvmValueToResultID(builder, llDst), zero ? SPIRV::ResultIDInvalid : llvmValueToResultID(builder, llByte), zero, bytes,
							attribute ? DynamicLLVM::LLVMGetEnumAttributeValue(attribute) : 0);
						break;
					}

					if (name.substr(0, 12) == "llvm.memcpy.") {
						auto llDst = DynamicLLVM::LLVMGetOperand(inst, 0);
						auto llSrc = DynamicLLVM::LLVMGetOperand(inst, 1);
						auto llLen = DynamicLLVM::LLVMGetOperand(inst, 2);
						if (!DynamicLLVM::LLVMIsAConstantInt(llLen)) {
							throw std::runtime_error("Unsupported non-constant llvm.memcpy length");
						}
						uint64_t bytes = DynamicLLVM::LLVMConstIntGetZExtValue(llLen);
						if (bytes == 0) {
							break;
						}
						auto dstID = llvmValueToResultID(builder, llDst);
						auto srcID = llvmValueToResultID(builder, llSrc);
						// the parameter attributes of the call's arguments are indexed from 1
						auto alignOf = [&](unsigned argument) -> uint64_t {
							auto kind = DynamicLLVM::LLVMGetEnumAttributeKindForName("align", 5);
							auto attribute = DynamicLLVM::LLVMGetCallSiteEnumAttribute(inst, argument + 1, kind);
							return attribute ? DynamicLLVM::LLVMGetEnumAttributeValue(attribute) : 0;
						};
						if (!emitArraySpanMemcpy(builder, llDst, llSrc, dstID, srcID, bytes, alignOf(0), alignOf(1))) {
							emitMemcpy(builder, dstID, srcID, bytes, alignOf(0), alignOf(1));
						}
						break;
					}

					if (name == "air.get_read_sampler") {
						// the sampler that read() uses; it has no value of its own (see translateAirTexture)
						readSamplerCalls.insert(inst);
						break;
					}

					// a call that returns a texture, sampler or other pointer has no type to translate it to
					SPIRV::ResultID type;
					try {
						type = llvmTypeToSPIRVType(builder, targetType);
					} catch (const ImpossibleResultID& error) {
						throw ImpossibleResultID("call of " + std::string(name) + ": " + error.what());
					}

					auto meshIndex = [&](LLVMValueRef value) {
						auto result = llvmValueToResultID(builder, value);
						auto valueType = DynamicLLVM::LLVMTypeOf(value);
						if (DynamicLLVM::LLVMGetTypeKind(valueType) != LLVMIntegerTypeKind) {
							throw ImpossibleResultID("mesh index is not an integer");
						}
						if (DynamicLLVM::LLVMGetIntTypeWidth(valueType) == 32) return builder.encodeBitcast(u32Type, result);
						return builder.encodeUConvert(u32Type, result);
					};
					auto meshOutputElement = [&](SPIRV::ResultID variable, SPIRV::ResultID elementType,
						std::vector<SPIRV::ResultID> indices) {
						auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
							SPIRV::StorageClass::Output, elementType, 8));
						return builder.encodeAccessChain(pointer, variable, indices);
					};

					if (name == "_Z2CP.MTL_CONTROL_POINT_FN") {
						if (!postTessellationVertex || patchControlPointInputs.empty()) {
							throw ImpossibleResultID("control-point intrinsic is outside a patch function");
						}
						auto resultType = builder.reverseLookupType(type);
						if (!resultType || resultType->backingType != SPIRV::Type::BackingType::Structure
							|| resultType->structureMembers.size() != patchControlPointInputs.size()) {
							throw ImpossibleResultID("control-point intrinsic result does not match its patch input");
						}
						auto index = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
						std::vector<SPIRV::ResultID> members;
						for (const auto& input: patchControlPointInputs) {
							auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
								SPIRV::StorageClass::Input, input.interfaceType, 8));
							auto element = builder.encodeAccessChain(pointer, input.variable, { index });
							auto value = builder.encodeLoad(input.interfaceType, element);
							if (input.interfaceType != input.valueType) {
								value = convertInterfaceValue(builder, input.valueType, value);
							}
							members.push_back(value);
						}
						resID = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, type, members);
					} else if (name == "air.get_imageblock_width" || name == "air.get_imageblock_height") {
						if (_implicitImageblock) {
							auto size = name.back() == 'h' ? computeLocalSizeX : computeLocalSizeY;
							resID = builder.encodeUConvert(type, size);
						} else if (!_imageblock.global) {
							throw ImpossibleResultID(std::string(name) + " in a function without an explicit imageblock");
						} else {
							auto size = builder.declareConstantScalar<uint32_t>(1,
								name.back() == 'h' ? imageblockWidthSpecializationID : imageblockHeightSpecializationID);
							resID = builder.encodeUConvert(type, size);
						}
					} else if (name == "air.get_imageblock_samples" || name == "air.get_imageblock_num_colors") {
						if (!_imageblock.global && !_implicitImageblock) {
							throw ImpossibleResultID(std::string(name) + " in a function without an explicit imageblock");
						}
						resID = integerConstantOfType(builder, type, 1);
					} else if (name == "air.get_color_coverage_mask" && _implicitImageblock) {
						resID = integerConstantOfType(builder, type, 1);
					} else if (name == "air.pack.unorm.rg11b10f.v3f16"
						&& DynamicLLVM::LLVMGetValueKind(DynamicLLVM::LLVMGetOperand(inst, 0)) == LLVMConstantAggregateZeroValueKind) {
						// Zero is represented by zero in every channel of the public R11G11B10 floating-point format.
						resID = integerConstantOfType(builder, type, 0);
					} else if (name == "air.set_threadgroups_per_grid_mesh_properties") {
						if (funcInfo.type != FunctionType::Object || objectGridVariable == SPIRV::ResultIDInvalid) {
							throw ImpossibleResultID("mesh grid size is set outside an object function");
						}
						auto grid = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1));
						auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
							SPIRV::StorageClass::Workgroup, u32Type, 8));
						for (uint32_t component = 0; component < 3; ++component) {
							auto value = builder.encodeCompositeExtract(intType, grid, { component });
							builder.encodeStore(builder.encodeAccessChain(pointer, objectGridVariable,
								{ builder.declareConstantScalar<uint32_t>(component) }), builder.encodeBitcast(u32Type, value));
						}
					} else if (name == "air.set_position_mesh") {
						auto index = meshIndex(DynamicLLVM::LLVMGetOperand(inst, 1));
						auto pointer = meshOutputElement(meshPositionVariable, vec4Type, { index });
						builder.encodeStore(pointer, llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 2)));
					} else if (name.rfind("air.set_vertex_data_mesh.", 0) == 0) {
						auto locationValue = DynamicLLVM::LLVMGetOperand(inst, 1);
						if (!DynamicLLVM::LLVMIsAConstantInt(locationValue)) throw ImpossibleResultID("mesh vertex output has a dynamic location");
						auto found = meshVertexVariables.find(DynamicLLVM::LLVMConstIntGetZExtValue(locationValue));
						if (found == meshVertexVariables.end()) throw ImpossibleResultID("mesh vertex output has an unknown location");
						auto value = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 3));
						auto valueType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 3)));
						builder.encodeStore(meshOutputElement(found->second, valueType,
							{ meshIndex(DynamicLLVM::LLVMGetOperand(inst, 2)) }), value);
					} else if (name.rfind("air.set_primitive_data_mesh.", 0) == 0) {
						auto locationValue = DynamicLLVM::LLVMGetOperand(inst, 1);
						if (!DynamicLLVM::LLVMIsAConstantInt(locationValue)) throw ImpossibleResultID("mesh primitive output has a dynamic location");
						auto found = meshPrimitiveVariables.find(DynamicLLVM::LLVMConstIntGetZExtValue(locationValue));
						if (found == meshPrimitiveVariables.end()) throw ImpossibleResultID("mesh primitive output has an unknown location");
						auto value = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 3));
						auto valueType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 3)));
						builder.encodeStore(meshOutputElement(found->second, valueType,
							{ meshIndex(DynamicLLVM::LLVMGetOperand(inst, 2)) }), value);
					} else if (name == "air.set_primitive_culled_mesh") {
						auto value = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 2));
						auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
							SPIRV::StorageClass::Workgroup, u32Type, 8));
						builder.encodeStore(builder.encodeAccessChain(pointer, meshCullStagingVariable,
							{ meshIndex(DynamicLLVM::LLVMGetOperand(inst, 1)) }),
							builder.encodeOp(SPIRV::Opcode::Select, u32Type, { value,
								builder.declareConstantScalar<uint32_t>(1), builder.declareConstantScalar<uint32_t>(0) }));
					} else if (name.rfind("air.set_render_target_array_index_mesh.", 0) == 0 || name.rfind("air.set_viewport_array_index_mesh.", 0) == 0
						|| name == "air.set_primitive_id_mesh") {
						auto variable = name.rfind("air.set_render_target_array_index_mesh.", 0) == 0 ? meshLayerVariable
							: name.rfind("air.set_viewport_array_index_mesh.", 0) == 0 ? meshViewportVariable : meshPrimitiveIdVariable;
						auto value = meshIndex(DynamicLLVM::LLVMGetOperand(inst, 2));
						builder.encodeStore(meshOutputElement(variable, u32Type,
							{ meshIndex(DynamicLLVM::LLVMGetOperand(inst, 1)) }), value);
					} else if (name == "air.set_index_mesh") {
						auto linear = meshIndex(DynamicLLVM::LLVMGetOperand(inst, 1));
						auto value = meshIndex(DynamicLLVM::LLVMGetOperand(inst, 2));
						auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
							SPIRV::StorageClass::Workgroup, u32Type, 8));
						builder.encodeStore(builder.encodeAccessChain(pointer,
							meshPrimitiveIndicesStagingVariable, { linear }), value);
					} else if (name.rfind("air.set_indices_mesh.", 0) == 0) {
						auto first = meshIndex(DynamicLLVM::LLVMGetOperand(inst, 1));
						auto llvmValue = DynamicLLVM::LLVMGetOperand(inst, 2);
						auto llvmType = DynamicLLVM::LLVMTypeOf(llvmValue);
						if (DynamicLLVM::LLVMGetTypeKind(llvmType) != LLVMVectorTypeKind) {
							throw ImpossibleResultID("mesh indices are not a vector");
						}
						auto value = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 2));
						auto sourceElementType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetElementType(llvmType));
						for (uint32_t component = 0; component < DynamicLLVM::LLVMGetVectorSize(llvmType); ++component) {
							auto linear = component == 0 ? first : builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type,
								first, builder.declareConstantScalar<uint32_t>(component));
							auto element = builder.encodeCompositeExtract(sourceElementType, value, { component });
							element = builder.encodeUConvert(u32Type, element);
							auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
								SPIRV::StorageClass::Workgroup, u32Type, 8));
							builder.encodeStore(builder.encodeAccessChain(pointer,
								meshPrimitiveIndicesStagingVariable, { linear }), element);
						}
					} else if (name == "air.set_primitive_count_mesh") {
						builder.encodeStore(meshPrimitiveCountVariable, meshIndex(DynamicLLVM::LLVMGetOperand(inst, 1)));
					} else if (name == "air.is_function_constant_defined") {
						// the argument is the constant's variable, possibly through a pointer cast
						auto constant = DynamicLLVM::LLVMGetOperand(inst, 0);
						if (DynamicLLVM::LLVMGetValueKind(constant) == LLVMConstantExprValueKind) {
							constant = DynamicLLVM::LLVMGetOperand(constant, 0);
						}
						auto defined = functionConstantDefined.find(constant);
						if (defined == functionConstantDefined.end()) {
							throw ImpossibleResultID("air.is_function_constant_defined of something that is not a function constant");
						}
						if (auto reflected = functionConstantInfoIndex.find(constant); reflected != functionConstantInfoIndex.end()) {
							funcInfo.functionConstants[reflected->second].required = false;
						}
						resID = defined->second;
					} else if (name.compare(0, 41, "air.normalize_function_constant_predicate") == 0) {
						// a predicate is any non-zero byte; the constants this function reads are 0 or 1 already
						resID = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
					} else if (name == "air.convert.f.v2f32.u.v2i32") {
						auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);

						resID = builder.encodeConvertUToF(type, llvmValueToResultID(builder, arg));
					} else if (name == "air.wg.barrier") {
						// threadgroup_barrier(flags): every thread of the group arrives before any continues, and the
						// memory the flags name is made visible to the group
						auto flags = DynamicLLVM::LLVMGetOperand(inst, 0);
						if (DynamicLLVM::LLVMGetNumOperands(inst) < 2 || !DynamicLLVM::LLVMIsAConstantInt(flags)) {
							throw ImpossibleResultID("threadgroup barrier without constant memory flags");
						}
						auto memFlags = DynamicLLVM::LLVMConstIntGetZExtValue(flags);
						uint32_t semantics = barrierSemantics(memFlags);
						// scopes: Device 1, Workgroup 2
						builder.encodeOpWithoutResult(SPIRV::Opcode::ControlBarrier, {
							builder.declareConstantScalar<uint32_t>(2),
							builder.memoryScope((memFlags & 1) ? 1 : 2),
							builder.declareConstantScalar<uint32_t>(builder.memorySemantics(semantics)),
						});
					} else if (name == "air.atomic.fence") {
						// atomic_thread_fence(flags, order, scope): memory the flags name is ordered for the threads of the scope
						if (DynamicLLVM::LLVMGetNumOperands(inst) < 4) {
							throw ImpossibleResultID("atomic fence has too few arguments");
						}
						auto flags = DynamicLLVM::LLVMGetOperand(inst, 0);
						auto order = DynamicLLVM::LLVMGetOperand(inst, 1);
						auto scope = DynamicLLVM::LLVMGetOperand(inst, 2);
						if (!DynamicLLVM::LLVMIsAConstantInt(flags) || !DynamicLLVM::LLVMIsAConstantInt(order) || !DynamicLLVM::LLVMIsAConstantInt(scope)) {
							throw ImpossibleResultID("atomic fence with a flags, order or scope that is not constant");
						}
						auto memFlags = DynamicLLVM::LLVMConstIntGetZExtValue(flags);
						// AIR's scopes: thread 0, threadgroup 1, device 2, simdgroup 4; SPIR-V's: Device 1, Workgroup 2, Subgroup 3
						auto airScope = DynamicLLVM::LLVMConstIntGetZExtValue(scope);
						if (airScope != 0 && airScope != 1 && airScope != 2 && airScope != 4) {
							throw ImpossibleResultID("atomic fence with an unknown scope " + std::to_string(airScope));
						}
						// a relaxed fence orders nothing, and neither does one of no memory Vulkan has or one for the thread alone,
						// whose accesses are in order anyway
						uint32_t semantics = barrierSemantics(memFlags);
						if (DynamicLLVM::LLVMConstIntGetZExtValue(order) != 0 && airScope != 0 && semantics != 0) {
							if (airScope == 4) {
								// Vulkan allows the subgroup scope with subgroup operations only
								builder.requireCapability(SPIRV::Capability::GroupNonUniform);
							}
							builder.encodeOpWithoutResult(SPIRV::Opcode::MemoryBarrier, {
								builder.memoryScope(airScope == 2 ? 1 : (airScope == 1 ? 2 : 3)),
								builder.declareConstantScalar<uint32_t>(builder.memorySemantics(semantics)),
							});
						}
					} else if (name == "air.simdgroup.barrier") {
						// simdgroup_barrier(flags, ...): the threads of the subgroup arrive before any continues; the memory
						// the flags name is made visible to them
						auto flags = DynamicLLVM::LLVMGetNumOperands(inst) < 2 ? nullptr : DynamicLLVM::LLVMGetOperand(inst, 0);
						if (!flags || !DynamicLLVM::LLVMIsAConstantInt(flags)) {
							throw ImpossibleResultID("simdgroup barrier without constant memory flags");
						}
						auto memFlags = DynamicLLVM::LLVMConstIntGetZExtValue(flags);
						uint32_t semantics = barrierSemantics(memFlags);
						// scope: Subgroup 3, which Vulkan allows with subgroup operations only
						builder.requireCapability(SPIRV::Capability::GroupNonUniform);
						builder.encodeOpWithoutResult(SPIRV::Opcode::ControlBarrier, {
							builder.declareConstantScalar<uint32_t>(3),
							builder.declareConstantScalar<uint32_t>(3),
							builder.declareConstantScalar<uint32_t>(builder.memorySemantics(semantics)),
						});
					} else if (name == "air.get_simdgroup_size.i16" || name == "air.get_simdgroup_size.i32") {
						// the threads of a simdgroup, as [[threads_per_simdgroup]] has them
						builder.requireCapability(SPIRV::Capability::GroupNonUniform);
						auto size = computeInput(SPIRV::BuiltinID::SubgroupSize, u32Type);
						resID = name.back() == '6' ? encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, type, { size }) : builder.encodeBitcast(type, size);
					} else if (name.rfind("air.simdgroup_matrix_8x8_", 0) == 0 || name.rfind(simdgroupMatrixThreadElement, 0) == 0) {
						resID = translateSimdgroupMatrix(builder, inst, name, type, [&]() {
							builder.requireCapability(SPIRV::Capability::GroupNonUniform);
							return computeInput(SPIRV::BuiltinID::SubgroupLocalInvocationId, u32Type);
						});
					} else if (translateAirInterpolant(builder, inst, name, type, resID)) {
						// handled
					} else if (translateAirSimd(builder, inst, name, type, funcInfo.type, !discardingBlocks.empty(), bb == blocks.front(), [&](SPIRV::BuiltinID builtin) {
						if (builtin == SPIRV::BuiltinID::HelperInvocation) {
							return computeInput(builtin, builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {})));
						}
						builder.requireCapability(SPIRV::Capability::GroupNonUniform);
						return computeInput(builtin, u32Type);
					}, resID)) {
						// handled
					} else if (translateAirAtomic(builder, inst, name, type, resID)) {
						// handled
					} else if (translateFunnelShift(builder, inst, name, type, resID)) {
						// handled
					} else if (name == "air.get_num_samples.i32") {
						// get_num_samples(), a constant of the pipeline
						if (funcInfo.type != FunctionType::Fragment) {
							throw ImpossibleResultID("get_num_samples() outside of a fragment function");
						}
						funcInfo.numSamplesSpecializationID = numSamplesSpecializationID;
						if (numSamplesConstant == SPIRV::ResultIDInvalid) {
							numSamplesConstant = builder.declareConstantScalar<uint32_t>(1, numSamplesSpecializationID);
						}
						resID = builder.encodeBitcast(type, numSamplesConstant);
					} else if (name == "air.discard_fragment") {
						if (ordered) {
							builder.requireCapability(SPIRV::Capability::DemoteToHelperInvocationEXT);
							builder.requireExtension("SPV_EXT_demote_to_helper_invocation");
							builder.encodeOpWithoutResult(SPIRV::Opcode::DemoteToHelperInvocationEXT, {});
						} else {
							builder.encodeOpWithoutResult(SPIRV::Opcode::Kill, {});
							blockTerminated = true;
						}
					} else if (name.substr(0, 12) == "air.is_null_" && DynamicLLVM::LLVMGetNumOperands(inst) == 2 && heapTextureLoads.count(DynamicLLVM::LLVMGetOperand(inst, 0))) {
						// element 0 of the heap is no texture: a nil member holds ID 0
						auto index = heapIndices.find(DynamicLLVM::LLVMGetOperand(inst, 0));
						if (index == heapIndices.end()) {
							throw ImpossibleResultID("a texture from an argument buffer is used before it is loaded");
						}
						resID = builder.encodeOp(SPIRV::Opcode::IEqual, type, { index->second, builder.declareConstantScalar<uint32_t>(0) });
					} else if (name.rfind("air.load.implicit_imageblock.", 0) == 0
						|| name.rfind("air.store.implicit_imageblock.", 0) == 0) {
						const bool write = name.rfind("air.store.", 0) == 0;
						const unsigned attachmentOperand = write ? 1 : 0;
						const unsigned coordinateOperand = write ? 2 : 1;
						auto attachmentValue = DynamicLLVM::LLVMGetOperand(inst, attachmentOperand);
						if (!DynamicLLVM::LLVMIsAConstantInt(attachmentValue)) {
							throw ImpossibleResultID("implicit imageblock attachment is not constant");
						}
						auto found = tileImages.find(DynamicLLVM::LLVMConstIntGetZExtValue(attachmentValue));
						if (found == tileImages.end()) throw ImpossibleResultID("implicit imageblock accesses an undeclared attachment");
						const TileImage& tile = found->second;
						auto coordinateValue = DynamicLLVM::LLVMGetOperand(inst, coordinateOperand);
						auto coordinate = llvmValueToResultID(builder, coordinateValue);
						auto coordinateType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(coordinateValue));
						auto coordinateInfo = *builder.reverseLookupType(coordinateType);
						if (coordinateInfo.backingType != SPIRV::Type::BackingType::Vector || coordinateInfo.entryCount != 2) {
							throw ImpossibleResultID("implicit imageblock coordinate is not a two-component integer");
						}
						auto coordinateComponent = coordinateInfo.targetType;
						auto x = builder.encodeCompositeExtract(coordinateComponent, coordinate, { 0 });
						auto y = builder.encodeCompositeExtract(coordinateComponent, coordinate, { 1 });
						x = encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, u32Type, { x });
						y = encodeUnsignedResultOp(builder, SPIRV::Opcode::UConvert, u32Type, { y });
						auto group = computeInput(SPIRV::BuiltinID::WorkgroupId, uvec3Type);
						auto groupX = builder.encodeCompositeExtract(u32Type, group, { 0 });
						auto groupY = builder.encodeCompositeExtract(u32Type, group, { 1 });
						auto globalX = builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type, x,
							builder.encodeArithBinop(SPIRV::Opcode::IMul, u32Type, groupX, computeLocalSizeX));
						auto globalY = builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type, y,
							builder.encodeArithBinop(SPIRV::Opcode::IMul, u32Type, groupY, computeLocalSizeY));
						auto global = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, tileCoordinateType, { globalX, globalY });
						auto image = builder.encodeLoad(tile.imageType, tile.variable);
						auto key = std::make_pair(tile.imageType, write);
						auto access = tileImageAccess.find(key);
						if (access == tileImageAccess.end()) {
							std::vector<SPIRV::ResultID> parameters { tile.imageType, tileCoordinateType };
							if (write) parameters.push_back(tile.texelType);
							auto accessType = builder.declareType(SPIRV::Type(SPIRV::Type::FunctionTag {},
								write ? voidType : tile.texelType, parameters, 8));
							access = tileImageAccess.emplace(key, builder.declareFunction(accessType)).first;
						}
						std::string_view base;
						size_t components = 0;
						splitMetalTypeName(tile.typeName, base, components);
						auto sampledComponent = builder.reverseLookupType(tile.texelType)->targetType;
						auto sampledType = components == 1 ? sampledComponent
							: builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, components, sampledComponent));
						if (!write) {
							builder.requireCapability(SPIRV::Capability::StorageImageReadWithoutFormat);
							auto texel = builder.encodeOp(SPIRV::Opcode::FunctionCall, tile.texelType, { access->second.id, image, global });
							if (base == "half" || base == "float") {
								auto flag = srgbWriteFlag(nullptr, tile.variable);
								if (flag != SPIRV::ResultIDInvalid) {
									texel = builder.encodeOp(SPIRV::Opcode::Select, tile.texelType, { flag, decodeSrgb(builder, texel), texel });
								}
							}
							auto value = components == 4 ? texel : components == 1
								? builder.encodeCompositeExtract(sampledComponent, texel, { 0 })
								: builder.encodeVectorShuffle(sampledType, texel, texel,
									components == 2 ? std::vector<uint32_t>{ 0, 1 } : std::vector<uint32_t>{ 0, 1, 2 });
							resID = convertTexel(builder, value, sampledType, type);
						} else {
							builder.requireCapability(SPIRV::Capability::StorageImageWriteWithoutFormat);
							auto value = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
							auto valueType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(DynamicLLVM::LLVMGetOperand(inst, 0)));
							value = convertTexel(builder, value, valueType, sampledType);
							std::vector<SPIRV::ResultID> channels;
							for (size_t component = 0; component < components; ++component) {
								channels.push_back(components == 1 ? value
									: builder.encodeCompositeExtract(sampledComponent, value, { static_cast<uint32_t>(component) }));
							}
							auto componentInfo = *builder.reverseLookupType(sampledComponent);
							while (channels.size() < 3) channels.push_back(componentInfo.backingType == SPIRV::Type::BackingType::FloatingPoint
								? floatConstantOfType(builder, sampledComponent, 0) : integerConstantOfType(builder, sampledComponent, 0));
							if (channels.size() < 4) channels.push_back(componentInfo.backingType == SPIRV::Type::BackingType::FloatingPoint
								? floatConstantOfType(builder, sampledComponent, 1) : integerConstantOfType(builder, sampledComponent, 1));
							auto texel = builder.encodeOp(SPIRV::Opcode::CompositeConstruct, tile.texelType, channels);
							if (base == "half" || base == "float") {
								auto flag = srgbWriteFlag(nullptr, tile.variable);
								if (flag != SPIRV::ResultIDInvalid) {
									texel = builder.encodeOp(SPIRV::Opcode::Select, tile.texelType, { flag, encodeSrgb(builder, texel), texel });
								}
							}
							builder.encodeOp(SPIRV::Opcode::FunctionCall, voidType, { access->second.id, image, global, texel });
						}
					} else if (translateAirTexture(builder, inst, name, type, funcInfo.type, [&](LLVMValueRef sampler) {
						if (heapSamplerLoads.count(sampler)) {
							auto samplerType = builder.declareType(SPIRV::Type(SPIRV::Type::SamplerTag {}));
							auto binding = heapComparisonSamplers.count(sampler) ? ResourceHeapBinding::ComparisonSamplers : ResourceHeapBinding::Samplers;
							return heapElement(sampler, samplerType, binding, resourceHeapSamplerCount);
						}
						auto constantSampler = constantSamplers.find(sampler);
						return constantSampler != constantSamplers.end() ? constantSampler->second : llvmValueToResultID(builder, sampler);
					}, [&](LLVMValueRef sampler) {
						return readSamplerCalls.count(sampler) != 0;
					}, [&](LLVMValueRef texture) {
						if (name.substr(0, 17) == "air.read_texture_") {
							auto faces = cubeFaceVariables.find(texture);
							if (faces != cubeFaceVariables.end()) {
								return faces->second;
							}
						}
						if (!heapTextureLoads.count(texture)) {
							return SPIRV::ResultIDInvalid;
						}
						SPIRV::ResultID imageType;
						ResourceHeapBinding binding;
						heapTextureAccess(builder, inst, name, heapWrittenTextures.count(texture) != 0, imageType, binding);
						return heapElement(texture, imageType, binding, resourceHeapTextureCount);
					}, [&](SPIRV::ResultID pointer) {
						return nonUniformHeapPointers.count(pointer) != 0;
					}, [&](SPIRV::ResultID pointer) {
						return pixelSamplers.count(pointer) != 0;
					}, [&](SPIRV::ResultID texture) {
						auto binding = textureBindingOfVariable.find(texture);
						if (binding != textureBindingOfVariable.end()) {
							funcInfo.bindings[binding->second].pixelSampled = true;
						}
					}, srgbWriteFlag, [&](LLVMValueRef texture) {
						auto element = arrayElements.find(texture);
						if (element == arrayElements.end()) {
							return SPIRV::ResultIDInvalid;
						}
						return builder.encodeArithBinop(SPIRV::Opcode::IMul, builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 32, false)), element->second.index, builder.declareConstantScalar<uint32_t>(storageLevelArraySize));
					}, resID)) {
						// handled
					} else if (translateCopysign(builder, inst, name, type, resID)) {
						// handled
					} else if (translateFusedMultiplyAdd(builder, inst, name, type, resID)) {
						// handled
					} else if (translateMinMaxIntrinsic(builder, inst, name, type, resID)) {
						// handled
					} else if (isFloatWidthConversion(name)) {
						auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);

						resID = builder.encodeFConvert(type, llvmValueToResultID(builder, arg));
					} else if (name == "air.dot.v3f32" || name == "air.dot.v4f32") {
						auto operand1 = DynamicLLVM::LLVMGetOperand(inst, 0);
						auto operand2 = DynamicLLVM::LLVMGetOperand(inst, 1);

						resID = builder.encodeArithBinop(SPIRV::Opcode::Dot, type, llvmValueToResultID(builder, operand1), llvmValueToResultID(builder, operand2));
					} else if (name == "air.fast_rsqrt.f32") {
						auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);

						resID = builder.encodeInverseSqrt(type, llvmValueToResultID(builder, arg));
					} else if (name == "air.fast_saturate.f32") {
						auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);

						resID = builder.encodeFClamp(type, llvmValueToResultID(builder, arg), builder.declareConstantScalar<float>(0), builder.declareConstantScalar<float>(1));
					} else if (name == "air.fast_pow.f32") {
						auto base = DynamicLLVM::LLVMGetOperand(inst, 0);
						auto exponent = DynamicLLVM::LLVMGetOperand(inst, 1);

						resID = builder.encodePow(type, llvmValueToResultID(builder, base), llvmValueToResultID(builder, exponent));
					} else if (name == "air.fast_sqrt.f32") {
						auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);

						resID = builder.encodeSqrt(type, llvmValueToResultID(builder, arg));
					} else if (name == "air.fast_fmax.f32") {
						auto operand1 = DynamicLLVM::LLVMGetOperand(inst, 0);
						auto operand2 = DynamicLLVM::LLVMGetOperand(inst, 1);

						resID = builder.encodeFMax(type, llvmValueToResultID(builder, operand1), llvmValueToResultID(builder, operand2));
					} else if (translateAirIntrinsic(builder, inst, name, type, resID)) {
						// handled
					} else if (translateOverflowIntrinsic(builder, inst, name, type, resID)) {
						// handled
					} else if (isUndefinedWeakFunction(DynamicLLVM::LLVMGetCalledValue(inst))) {
						throw ImpossibleResultID("calls the externally defined function " + std::string(name) + ", which no library defines, without testing that it is defined");
					} else {
						auto callee = DynamicLLVM::LLVMGetCalledValue(inst);
						if (callee && DynamicLLVM::LLVMGetValueKind(callee) == LLVMFunctionValueKind
							&& DynamicLLVM::LLVMGetFirstBasicBlock(callee)) {
							for (unsigned i = 0; i < DynamicLLVM::LLVMCountParams(callee); ++i) {
								if (textureUsedAtomically(DynamicLLVM::LLVMGetParam(callee, i))) {
									throw ImpossibleResultID("texture atomics through a non-inlined helper are not supported");
								}
							}
						}
						 throw std::runtime_error(std::string("Unsupported function call (name = ") + std::string(name) + ")");
					}

					if (resID != SPIRV::ResultIDInvalid) {
						builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
						builder.setResultType(resID, type);
					}
				} break;

				case LLVMAdd:
				case LLVMSub:
				case LLVMMul:
				case LLVMUDiv:
				case LLVMSDiv:
				case LLVMURem:
				case LLVMSRem:
				case LLVMShl:
				case LLVMLShr:
				case LLVMAShr:
				case LLVMAnd:
				case LLVMOr:
				case LLVMXor: {
					auto lhs = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
					auto rhs = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1));
					auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst));
					auto typeInst = *builder.reverseLookupType(type);
					auto component = typeInst.backingType == SPIRV::Type::BackingType::Vector ? *builder.reverseLookupType(typeInst.targetType) : typeInst;
					SPIRV::ResultID resID = SPIRV::ResultIDInvalid;

					if (component.backingType == SPIRV::Type::BackingType::Boolean) {
						// bitwise operations on i1 are logical ones on SPIR-V booleans
						SPIRV::Opcode logical;
						switch (opcode) {
							case LLVMAnd: logical = SPIRV::Opcode::LogicalAnd; break;
							case LLVMOr: logical = SPIRV::Opcode::LogicalOr; break;
							case LLVMXor: logical = SPIRV::Opcode::LogicalNotEqual; break;
							default: throw ImpossibleResultID("arithmetic on booleans");
						}
						resID = builder.encodeOp(logical, type, { lhs, rhs });
					} else {
						switch (opcode) {
							case LLVMAdd: resID = builder.encodeOp(SPIRV::Opcode::IAdd, type, { lhs, rhs }); break;
							case LLVMSub: resID = builder.encodeOp(SPIRV::Opcode::ISub, type, { lhs, rhs }); break;
							case LLVMMul: resID = builder.encodeOp(SPIRV::Opcode::IMul, type, { lhs, rhs }); break;
							case LLVMSDiv: resID = builder.encodeOp(SPIRV::Opcode::SDiv, type, { lhs, rhs }); break;
							case LLVMSRem: resID = builder.encodeOp(SPIRV::Opcode::SRem, type, { lhs, rhs }); break;
							case LLVMShl: resID = builder.encodeOp(SPIRV::Opcode::ShiftLeftLogical, type, { lhs, rhs }); break;
							case LLVMLShr: resID = builder.encodeOp(SPIRV::Opcode::ShiftRightLogical, type, { lhs, rhs }); break;
							case LLVMAShr: resID = builder.encodeOp(SPIRV::Opcode::ShiftRightArithmetic, type, { lhs, rhs }); break;
							case LLVMAnd: resID = builder.encodeOp(SPIRV::Opcode::BitwiseAnd, type, { lhs, rhs }); break;
							case LLVMOr: resID = builder.encodeOp(SPIRV::Opcode::BitwiseOr, type, { lhs, rhs }); break;
							case LLVMXor: resID = builder.encodeOp(SPIRV::Opcode::BitwiseXor, type, { lhs, rhs }); break;
							case LLVMUDiv:
							case LLVMURem: {
								// OpUDiv and OpUMod take and produce unsigned integers
								auto unsignedType = integerTypeWithSign(builder, type, false);
								resID = encodeUnsignedResultOp(builder, opcode == LLVMUDiv ? SPIRV::Opcode::UDiv : SPIRV::Opcode::UMod, type, {
									builder.encodeBitcast(unsignedType, lhs),
									builder.encodeBitcast(unsignedType, rhs),
								});
							} break;
							default: break;
						}
					}

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMFNeg: {
					auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst));
					auto resID = builder.encodeOp(SPIRV::Opcode::FNegate, type, { llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0)) });
					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMICmp: {
					auto op1 = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto op2 = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst));
					SPIRV::Opcode comparison;

					switch (DynamicLLVM::LLVMGetICmpPredicate(inst)) {
						case LLVMIntEQ: comparison = SPIRV::Opcode::IEqual; break;
						case LLVMIntNE: comparison = SPIRV::Opcode::INotEqual; break;
						case LLVMIntUGT: comparison = SPIRV::Opcode::UGreaterThan; break;
						case LLVMIntUGE: comparison = SPIRV::Opcode::UGreaterThanEqual; break;
						case LLVMIntULT: comparison = SPIRV::Opcode::ULessThan; break;
						case LLVMIntULE: comparison = SPIRV::Opcode::ULessThanEqual; break;
						case LLVMIntSGT: comparison = SPIRV::Opcode::SGreaterThan; break;
						case LLVMIntSGE: comparison = SPIRV::Opcode::SGreaterThanEqual; break;
						case LLVMIntSLT: comparison = SPIRV::Opcode::SLessThan; break;
						case LLVMIntSLE: comparison = SPIRV::Opcode::SLessThanEqual; break;
						default:
							throw std::runtime_error("TODO: handle icmp predicate: " + std::to_string(DynamicLLVM::LLVMGetICmpPredicate(inst)));
					}

					auto lhs = llvmValueToResultID(builder, op1);
					auto rhs = llvmValueToResultID(builder, op2);
					if (DynamicLLVM::LLVMGetTypeKind(DynamicLLVM::LLVMTypeOf(op1)) == LLVMPointerTypeKind) {
						// device and constant addresses are compared as integers, which is what they are
						auto uint64Type = builder.declareType(SPIRV::Type(SPIRV::Type::IntegerTag {}, 64, false));
						auto asAddress = [&](SPIRV::ResultID pointer) {
							auto pointerType = builder.reverseLookupType(builder.lookupResultType(pointer));
							if (!pointerType || pointerType->backingType != SPIRV::Type::BackingType::Pointer || pointerType->pointerStorageClass != SPIRV::StorageClass::PhysicalStorageBuffer) {
								throw ImpossibleResultID("comparison of pointers that are not device or constant addresses");
							}
							return builder.encodeConvertPtrToU(uint64Type, pointer);
						};
						lhs = asAddress(lhs);
						rhs = asAddress(rhs);
						auto resID = builder.encodeOp(comparison, type, { lhs, rhs });
						builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
						builder.setResultType(resID, type);
						break;
					}
					auto operandType = *builder.reverseLookupType(llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(op1)));
					auto operandComponent = operandType.backingType == SPIRV::Type::BackingType::Vector ? *builder.reverseLookupType(operandType.targetType) : operandType;
					if (operandComponent.backingType == SPIRV::Type::BackingType::Boolean) {
						// only equality is defined on SPIR-V booleans
						if (comparison != SPIRV::Opcode::IEqual && comparison != SPIRV::Opcode::INotEqual) {
							throw ImpossibleResultID("ordered comparison of booleans");
						}
						comparison = comparison == SPIRV::Opcode::IEqual ? SPIRV::Opcode::LogicalEqual : SPIRV::Opcode::LogicalNotEqual;
					}

					auto resID = builder.encodeOp(comparison, type, { lhs, rhs });

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMSelect: {
					// A select between two device or constant addresses yields one, with the physical pointer type
					// every such address has, as a pointer PHI does. Pointers to anything else (variables, textures,
					// samplers) are refused: SPIR-V can't select between them without variable pointers.
					auto lltype = DynamicLLVM::LLVMTypeOf(inst);
					bool pointer = DynamicLLVM::LLVMGetTypeKind(lltype) == LLVMPointerTypeKind;
					auto type = llvmTypeToSPIRVType(builder, lltype, pointer);
					auto condition = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 0));
					auto ifTrue = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 1));
					auto ifFalse = llvmValueToResultID(builder, DynamicLLVM::LLVMGetOperand(inst, 2));
					if (pointer && (builder.lookupResultType(ifTrue) != type || builder.lookupResultType(ifFalse) != type)) {
						// what selectAtUses could not move into the uses, when both operands are of that kind
						auto kindOf = [&](SPIRV::ResultID operand) {
							auto operandType = builder.reverseLookupType(builder.lookupResultType(operand));
							if (!operandType || operandType->backingType != SPIRV::Type::BackingType::Pointer) {
								return 0;
							}
							auto pointee = builder.reverseLookupType(operandType->targetType);
							// a texture bound per level is an array of images
							if (pointee && pointee->backingType == SPIRV::Type::BackingType::Array) {
								pointee = builder.reverseLookupType(pointee->targetType);
							}
							if (pointee && (pointee->backingType == SPIRV::Type::BackingType::Image || pointee->backingType == SPIRV::Type::BackingType::Sampler)) {
								return 1;
							}
							return isLogicalStorageClass(operandType->pointerStorageClass) ? 2 : 0;
						};
						auto kind = kindOf(ifTrue);
						if (kind == 1 && kindOf(ifFalse) == 1) {
							throw ImpossibleResultID("select between textures or samplers that is used other than by intrinsics that read them");
						}
						if (kind == 2 && kindOf(ifFalse) == 2) {
							throw ImpossibleResultID("select between pointers to local or constant objects that is used other than by getelementptr, load and store");
						}
						throw ImpossibleResultID("select operand is not a physical buffer address");
					}
					auto resID = builder.encodeOp(SPIRV::Opcode::Select, type, { condition, ifTrue, ifFalse });

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMFMul:
				case LLVMFDiv:
				case LLVMFAdd:
				case LLVMFSub:
				case LLVMFRem: {
					auto op1 = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto op2 = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);
					SPIRV::Opcode binop;

					switch (opcode) {
						case LLVMFMul: binop = SPIRV::Opcode::FMul; break;
						case LLVMFDiv: binop = SPIRV::Opcode::FDiv; break;
						case LLVMFAdd: binop = SPIRV::Opcode::FAdd; break;
						case LLVMFSub: binop = SPIRV::Opcode::FSub; break;
						// frem takes the sign of the dividend, as OpFRem does
						case LLVMFRem: binop = SPIRV::Opcode::FRem; break;
						default:
							break;
					}

					auto resID = builder.encodeArithBinop(binop, type, llvmValueToResultID(builder, op1), llvmValueToResultID(builder, op2));

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMShuffleVector: {
					auto vec1 = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto vec2 = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);

					std::vector<uint32_t> components(DynamicLLVM::LLVMGetNumMaskElements(inst));

					for (size_t i = 0; i < components.size(); ++i) {
						auto val = DynamicLLVM::LLVMGetMaskValue(inst, i);
						components[i] = (val == DynamicLLVM::LLVMGetUndefMaskElem()) ? UINT32_MAX : val;
					}

					SPIRV::ResultID resID;
					if (isOneComponentVector(targetType) || isOneComponentVector(DynamicLLVM::LLVMTypeOf(vec1))) {
						// a one-component vector is a scalar, which OpVectorShuffle does not take: pick the elements one by one
						auto elementType = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMGetElementType(targetType));
						unsigned firstSize = DynamicLLVM::LLVMGetVectorSize(DynamicLLVM::LLVMTypeOf(vec1));
						std::vector<SPIRV::ResultID> elements;
						for (auto component: components) {
							if (component == UINT32_MAX) {
								elements.push_back(builder.declareUndefinedValue(elementType));
								continue;
							}
							auto source = component < firstSize ? vec1 : vec2;
							auto index = component < firstSize ? component : component - firstSize;
							auto sourceID = llvmValueToResultID(builder, source);
							elements.push_back(isOneComponentVector(DynamicLLVM::LLVMTypeOf(source)) ? sourceID : builder.encodeCompositeExtract(elementType, sourceID, { index }));
						}
						resID = elements.size() == 1 ? elements[0] : builder.encodeOp(SPIRV::Opcode::CompositeConstruct, type, elements);
					} else {
						resID = builder.encodeVectorShuffle(type, llvmValueToResultID(builder, vec1), llvmValueToResultID(builder, vec2), components);
					}

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMInsertValue: {
					auto composite = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto part = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);

					auto llindices = DynamicLLVM::LLVMGetIndices(inst);
					std::vector<uint32_t> indices(llindices, llindices + DynamicLLVM::LLVMGetNumIndices(inst));

					auto resID = builder.encodeCompositeInsert(type, llvmValueToResultID(builder, part), llvmValueToResultID(builder, composite), indices);

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMExtractValue: {
					auto composite = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);

					auto llindices = DynamicLLVM::LLVMGetIndices(inst);
					std::vector<uint32_t> indices(llindices, llindices + DynamicLLVM::LLVMGetNumIndices(inst));

					auto resID = builder.encodeCompositeExtract(type, llvmValueToResultID(builder, composite), indices);

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMInsertElement: {
					auto vector = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto component = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto index = DynamicLLVM::LLVMGetOperand(inst, 2);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);

					// an element of a simdgroup matrix is set by a load (see lowerSimdgroupMatrixMemory), at a constant index
					if (isSimdgroupMatrixType(targetType)) {
						if (!DynamicLLVM::LLVMIsAConstantInt(index)) {
							throw ImpossibleResultID("an element of a simdgroup matrix is set at an index only known at run time");
						}
						auto resID = builder.encodeCompositeInsert(type, llvmValueToResultID(builder, component), llvmValueToResultID(builder, vector), { static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(index)) });
						builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
						builder.setResultType(resID, type);
						break;
					}

					// inserting the only component of a one-component vector makes the vector that component
					auto resID = isOneComponentVector(targetType)
						? llvmValueToResultID(builder, component)
						: builder.encodeVectorInsertDynamic(type, llvmValueToResultID(builder, vector), llvmValueToResultID(builder, component), llvmValueToResultID(builder, index));

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMExtractElement: {
					auto vector = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto index = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto targetType = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, targetType);

					// a simdgroup matrix's elements are read by a store (see lowerSimdgroupMatrixMemory), at a constant index
					if (isSimdgroupMatrixType(DynamicLLVM::LLVMTypeOf(vector))) {
						if (!DynamicLLVM::LLVMIsAConstantInt(index)) {
							throw ImpossibleResultID("an element of a simdgroup matrix is read at an index only known at run time");
						}
						auto resID = builder.encodeCompositeExtract(type, llvmValueToResultID(builder, vector), { static_cast<uint32_t>(DynamicLLVM::LLVMConstIntGetZExtValue(index)) });
						builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
						builder.setResultType(resID, type);
						break;
					}

					auto resID = isWideVectorBitcast(vector)
						? encodeWideVectorElement(builder, vector, index, type)
						: isOneComponentVector(DynamicLLVM::LLVMTypeOf(vector))
						? llvmValueToResultID(builder, vector)
						: builder.encodeVectorExtractDynamic(type, llvmValueToResultID(builder, vector), llvmValueToResultID(builder, index));

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMRet: {
					if (DynamicLLVM::LLVMGetNumOperands(inst) > 0) {
						auto llval = DynamicLLVM::LLVMGetOperand(inst, 0);

						// should be the same as the function return value
						auto type = DynamicLLVM::LLVMTypeOf(llval);
						auto val = llvmValueToResultID(builder, llval);

						if (DynamicLLVM::LLVMGetTypeKind(type) == LLVMStructTypeKind) {
							auto structMemberCount = DynamicLLVM::LLVMGetNumContainedTypes(type);

							for (size_t i = 0; i < structMemberCount; ++i) {
								auto memberType = DynamicLLVM::LLVMStructGetTypeAtIndex(type, i);
								auto type = llvmTypeToSPIRVType(builder, memberType);
								auto elm = builder.encodeCompositeExtract(type, val, { static_cast<uint32_t>(i) });

								if (outputStoreKinds[i] == OutputStoreKind::Ignored) {
									continue;
								} else if (i == pointSizeOutputIndex) {
									builder.encodeStore(pointSizeVar, elm);
								} else if (i == _positionOutputIndex) {
									auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, type, 8));
									auto ptr = builder.encodeAccessChain(ptrType, perVertexVar, { builder.declareConstantScalar<int32_t>(0) });
									builder.encodeStore(ptr, elm);
								} else if (outputStoreKinds[i] == OutputStoreKind::ClipDistance) {
									std::vector<SPIRV::ResultID> elements;
									for (uint32_t element = 0; element < outputElementCounts[i]; ++element) {
										elements.push_back(outputElementCounts[i] == 1 ? elm
											: builder.encodeCompositeExtract(floatType, elm, { element }));
									}
									builder.encodeStore(_outputValueIDs[i], builder.encodeOp(SPIRV::Opcode::CompositeConstruct, _outputStoreTypes[i], elements));
								} else {
									if (_outputStoreTypes[i] != SPIRV::ResultIDInvalid) {
										auto from = *builder.reverseLookupType(type);
										auto to = *builder.reverseLookupType(_outputStoreTypes[i]);
										auto component = [&](const SPIRV::Type& valueType) {
											return valueType.backingType == SPIRV::Type::BackingType::Vector
												? *builder.reverseLookupType(valueType.targetType) : valueType;
										};
										elm = component(from).scalarWidth == component(to).scalarWidth
											? builder.encodeBitcast(_outputStoreTypes[i], elm)
											: convertInterfaceValue(builder, _outputStoreTypes[i], elm);
									}
									if (outputStoreKinds[i] == OutputStoreKind::SampleMask) {
										auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, _outputStoreTypes[i], 8));
										auto ptr = builder.encodeAccessChain(ptrType, _outputValueIDs[i], { builder.declareConstantScalar<uint32_t>(0) });
										builder.encodeStore(ptr, elm);
									} else {
										builder.encodeStore(_outputValueIDs[i], elm);
									}
								}
							}
						} else if (_positionOutputIndex == 0) {
							auto ptrType = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {}, SPIRV::StorageClass::Output, vec4Type, 8));
							auto ptr = builder.encodeAccessChain(ptrType, perVertexVar, { builder.declareConstantScalar<int32_t>(0) });
							builder.encodeStore(ptr, val);
						} else {
							if (_outputStoreTypes[0] != SPIRV::ResultIDInvalid) {
								val = convertInterfaceValue(builder, _outputStoreTypes[0], val);
							}
							builder.encodeStore(_outputValueIDs[0], val);
						}
					}

					if (meshStage) builder.encodeBranch(meshExitLabel);
					else builder.encodeReturn();
				} break;

				case LLVMFCmp: {
					auto op1 = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto op2 = DynamicLLVM::LLVMGetOperand(inst, 1);
					auto predicate = DynamicLLVM::LLVMGetFCmpPredicate(inst);

					// a vector comparison produces a vector of booleans
					auto type = llvmTypeToSPIRVType(builder, DynamicLLVM::LLVMTypeOf(inst));

					if (predicate == LLVMRealORD || predicate == LLVMRealUNO) {
						// OpOrdered and OpUnordered require the Kernel capability, which Vulkan lacks: test for NaNs instead
						auto lhs = llvmValueToResultID(builder, op1);
						auto rhs = llvmValueToResultID(builder, op2);
						auto unordered = builder.encodeOp(SPIRV::Opcode::LogicalOr, type, { builder.encodeOp(SPIRV::Opcode::IsNan, type, { lhs }), builder.encodeOp(SPIRV::Opcode::IsNan, type, { rhs }) });
						auto resID = predicate == LLVMRealUNO ? unordered : builder.encodeOp(SPIRV::Opcode::LogicalNot, type, { unordered });
						builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
						builder.setResultType(resID, type);
						break;
					}

					SPIRV::Opcode comparison;

					switch (predicate) {
						case LLVMRealOEQ: comparison = SPIRV::Opcode::FOrdEqual; break;
						case LLVMRealOGT: comparison = SPIRV::Opcode::FOrdGreaterThan; break;
						case LLVMRealOGE: comparison = SPIRV::Opcode::FOrdGreaterThanEqual; break;
						case LLVMRealOLT: comparison = SPIRV::Opcode::FOrdLessThan; break;
						case LLVMRealOLE: comparison = SPIRV::Opcode::FOrdLessThanEqual; break;
						case LLVMRealONE: comparison = SPIRV::Opcode::FOrdNotEqual; break;
						case LLVMRealUEQ: comparison = SPIRV::Opcode::FUnordEqual; break;
						case LLVMRealUGT: comparison = SPIRV::Opcode::FUnordGreaterThan; break;
						case LLVMRealUGE: comparison = SPIRV::Opcode::FUnordGreaterThanEqual; break;
						case LLVMRealULT: comparison = SPIRV::Opcode::FUnordLessThan; break;
						case LLVMRealULE: comparison = SPIRV::Opcode::FUnordLessThanEqual; break;
						case LLVMRealUNE: comparison = SPIRV::Opcode::FUnordNotEqual; break;
						default:
							throw std::runtime_error("TODO: handle fcmp predicate: " + std::to_string(predicate));
					}

					auto resID = builder.encodeOp(comparison, type, { llvmValueToResultID(builder, op1), llvmValueToResultID(builder, op2) });

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

#if LLVM_VERSION_MAJOR >= 23
				case LLVMUncondBr:
				case LLVMCondBr: {
#else
				case LLVMBr: {
#endif
					auto loop = cfgInfos.find(builder.lookupResultID(reinterpret_cast<uintptr_t>(bb)));
					if (loop != cfgInfos.end() && loop->second.type == CFGType::Loop) {
						builder.encodeLoopMerge(loop->second.mergeBlock, loop->second.continueBlock);
						auto selection = headerSelections.find(bb);
						if (selection != headerSelections.end()) {
							builder.encodeBranch(selection->second.first);
							builder.insertLabel(selection->second.first);
							builder.encodeSelectionMerge(selection->second.second);
						}
					}

					auto continueBlock = continueBlocks.find(bb);
					if (continueBlock != continueBlocks.end()) {
						builder.encodeBranch(continueBlock->second);
						builder.insertLabel(continueBlock->second);
					}

					if (DynamicLLVM::LLVMIsConditional(inst)) {
						auto condition = DynamicLLVM::LLVMGetCondition(inst);
						auto trueLabel = DynamicLLVM::LLVMBasicBlockAsValue(DynamicLLVM::LLVMGetSuccessor(inst, 0));
						auto falseLabel = DynamicLLVM::LLVMBasicBlockAsValue(DynamicLLVM::LLVMGetSuccessor(inst, 1));

						// TODO: detect more CFG structures

						auto it = cfgInfos.find(builder.lookupResultID(reinterpret_cast<uintptr_t>(bb)));

						if (it != cfgInfos.end() && it->second.type == CFGType::Selection) {
							builder.encodeSelectionMerge(it->second.mergeBlock);
						}

						builder.encodeBranchConditional(llvmValueToResultID(builder, condition), llvmValueToResultID(builder, trueLabel), llvmValueToResultID(builder, falseLabel));
					} else {
						auto label = DynamicLLVM::LLVMBasicBlockAsValue(DynamicLLVM::LLVMGetSuccessor(inst, 0));

						builder.encodeBranch(llvmValueToResultID(builder, label));
					}
				} break;

				case LLVMPHI: {
					auto lltype = DynamicLLVM::LLVMTypeOf(inst);
					auto result = builder.lookupResultID(reinterpret_cast<uintptr_t>(inst));
					auto type = builder.lookupResultType(result);
					bool pointer = DynamicLLVM::LLVMGetTypeKind(lltype) == LLVMPointerTypeKind;

					std::vector<std::pair<SPIRV::ResultID, SPIRV::ResultID>> variablesAndBlocks;
					std::vector<uintptr_t> forwardValues;

					auto opCount = DynamicLLVM::LLVMCountIncoming(inst);
					for (size_t i = 0; i < opCount; ++i) {
						auto incomingBlock = DynamicLLVM::LLVMGetIncomingBlock(inst, i);
						if (discardingBlocks.count(incomingBlock)) {
							continue;
						}
						auto variable = DynamicLLVM::LLVMGetIncomingValue(inst, i);
						auto valueKind = DynamicLLVM::LLVMGetValueKind(variable);
						bool undefinedPointer = pointer && (valueKind == LLVMUndefValueValueKind || valueKind == LLVMPoisonValueValueKind);
						if (pointer && !undefinedPointer) {
							pointerPhiOperands.emplace_back(variable, type);
						}
						auto label = llvmValueToResultID(builder, DynamicLLVM::LLVMBasicBlockAsValue(incomingBlock));

						// the edge now leaves from the block the branch was moved to
						auto continueBlock = continueBlocks.find(incomingBlock);
						if (continueBlock != continueBlocks.end()) {
							label = continueBlock->second;
						}
						auto selection = headerSelections.find(incomingBlock);
						if (selection != headerSelections.end()) {
							label = selection->second.first;
						}

						// a value coming in over a back edge may not have been translated yet
						bool forward = builder.lookupResultID(reinterpret_cast<uintptr_t>(variable)) == SPIRV::ResultIDInvalid &&
							valueKind == LLVMInstructionValueKind;
						auto value = SPIRV::ResultIDInvalid;
						if (undefinedPointer) {
							value = builder.declareUndefinedValue(type);
						} else if (!forward) {
							value = llvmValueToResultID(builder, variable);
						}
						variablesAndBlocks.emplace_back(value, label);
						forwardValues.push_back(forward ? reinterpret_cast<uintptr_t>(variable) : 0);
					}

					auto resID = builder.encodePhi(type, variablesAndBlocks, result, forwardValues);

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMBitCast: {
					if (auto array = argumentPointedInto(inst); array && resourceArrays.count(array)) {
						break;
					}
					if (isWideVectorBitcast(inst)) {
						for (auto use = DynamicLLVM::LLVMGetFirstUse(inst); use; use = DynamicLLVM::LLVMGetNextUse(use)) {
							auto user = DynamicLLVM::LLVMGetUser(use);
							if (DynamicLLVM::LLVMGetValueKind(user) != LLVMInstructionValueKind || DynamicLLVM::LLVMGetInstructionOpcode(user) != LLVMExtractElement) {
								throw ImpossibleResultID("bitcast to a vector of more than 4 components that is used other than by extractelement");
							}
						}
						break;
					}

					auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto argID = llvmValueToResultID(builder, arg);
					auto origType = builder.lookupResultType(argID);

					// AIR bitcasts texture handles as
					// "bitcast ptr addrspace(2) %x to ptr addrspace(2)". With
					// opaque pointers LLVMTypeOf reports the same bare pointer
					// for both sides, so the LLVM type carries no destination
					// pointee to translate, and none is recorded anywhere else
					// in the AIR either. The source operand's SPIR-V type does
					// carry one, so reuse that rather than failing the
					// translation; the bitcast is then inert on types. A
					// consumer that needs a different pointee re-types the
					// pointer itself -- see LLVMLoad.
					auto destinationType = DynamicLLVM::LLVMTypeOf(inst);
					auto origTypeInst = builder.reverseLookupType(origType);
					SPIRV::ResultID type;
					if (DynamicLLVM::LLVMGetTypeKind(destinationType) == LLVMPointerTypeKind
						&& origTypeInst && origTypeInst->backingType == SPIRV::Type::BackingType::Pointer) {
						type = origType;
					} else {
						type = llvmTypeToSPIRVType(builder, destinationType);
					}

					// ensure the resulting pointer storage class is the same as the input
					// pointer storage class. a storage class only exists on a pointer type,
					// so there is nothing to inherit from a non-pointer source, and nothing
					// at all from an operand with no type recorded -- which is every
					// constant, since declareConstantScalar and its siblings never call
					// setResultType. the recovered type then stands on its own. dereferencing
					// the missing lookup anyway did not report it: std::optional's operator*
					// on an empty optional neither throws nor crashes, it reads the zeroed
					// storage, in which pointerStorageClass is 0, i.e. UniformConstant, a
					// read-only class.
					auto typeInst = *builder.reverseLookupType(type);
					if (origTypeInst && origTypeInst->backingType == SPIRV::Type::BackingType::Pointer
						&& typeInst.backingType == SPIRV::Type::BackingType::Pointer) {
						typeInst.pointerStorageClass = origTypeInst->pointerStorageClass;
					}
					auto resultType = builder.declareType(typeInst);

					auto resID = typeInst.backingType == SPIRV::Type::BackingType::Pointer && resultType == origType
						? argID : builder.encodeBitcast(resultType, argID);

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, resultType);
				} break;

				case LLVMFPTrunc: {
					auto arg = DynamicLLVM::LLVMGetOperand(inst, 0);
					auto lltype = DynamicLLVM::LLVMTypeOf(inst);
					auto type = llvmTypeToSPIRVType(builder, lltype);
					auto argID = llvmValueToResultID(builder, arg);

					// TODO: check if this needs to be different (e.g. to use QuantizeToF16 or something like that)
					auto resID = builder.encodeFConvert(type, argID);

					builder.associateExistingResultID(resID, reinterpret_cast<uintptr_t>(inst));
					builder.setResultType(resID, type);
				} break;

				case LLVMUnreachable: {
					builder.encodeUnreachable();
				} break;

				default:
					throw std::runtime_error("Unhandled instruction opcode: " + std::to_string(opcode));
			}
		}
	}

	if (meshStage) {
		builder.insertLabel(meshExitLabel);
		builder.encodeOpWithoutResult(SPIRV::Opcode::ControlBarrier, {
			builder.declareConstantScalar<uint32_t>(2), builder.declareConstantScalar<uint32_t>(2),
			builder.declareConstantScalar<uint32_t>(0x108),
		});
		if (funcInfo.type == FunctionType::Object) {
			auto pointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Workgroup, u32Type, 8));
			std::vector<SPIRV::ResultID> operands;
			for (uint32_t component = 0; component < 3; ++component) {
				auto element = builder.encodeAccessChain(pointer, objectGridVariable,
					{ builder.declareConstantScalar<uint32_t>(component) });
				operands.push_back(builder.encodeLoad(u32Type, element));
			}
			if (taskPayloadVariable != SPIRV::ResultIDInvalid) operands.push_back(taskPayloadVariable);
			builder.encodeOpWithoutResult(SPIRV::Opcode::EmitMeshTasksEXT, operands);
		} else {
			auto boolType = builder.declareType(SPIRV::Type(SPIRV::Type::BooleanTag {}));
			auto first = builder.encodeOp(SPIRV::Opcode::IEqual, boolType, {
				computeInput(SPIRV::BuiltinID::LocalInvocationIndex, u32Type), builder.declareConstantScalar<uint32_t>(0),
			});
			auto writePrimitives = builder.reserveResultID();
			auto returnLabel = builder.reserveResultID();
			builder.encodeSelectionMerge(returnLabel);
			builder.encodeBranchConditional(first, writePrimitives, returnLabel);
			builder.insertLabel(writePrimitives);
			auto count = builder.encodeLoad(u32Type, meshPrimitiveCountVariable);
			auto stagedIndexPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Workgroup, u32Type, 8));
			auto outputIndexPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Output, meshPrimitiveIndexElementType, 8));
			auto boolPointer = builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
				SPIRV::StorageClass::Output, boolType, 8));
			auto writePrimitive = [&](SPIRV::ResultID index, auto linearIndex) {
				std::vector<SPIRV::ResultID> components;
				for (uint32_t component = 0; component < meshIndicesPerPrimitive; ++component) {
					components.push_back(builder.encodeLoad(u32Type, builder.encodeAccessChain(stagedIndexPointer,
						meshPrimitiveIndicesStagingVariable, { linearIndex(component) })));
				}
				auto value = meshIndicesPerPrimitive == 1 ? components.front()
					: builder.encodeOp(SPIRV::Opcode::CompositeConstruct,
						meshPrimitiveIndexElementType, components);
				// GLSL_EXT_mesh_shader: the indices of a primitive are written as a whole, never by component. Metal sets them one at a time.
				builder.encodeStore(builder.encodeAccessChain(outputIndexPointer, meshPrimitiveIndicesVariable, { index }), value);
				auto beyond = builder.encodeOp(SPIRV::Opcode::UGreaterThanEqual, boolType, { index, count });
				auto pointer = builder.encodeAccessChain(boolPointer, meshCullVariable,
					{ index, builder.declareConstantScalar<uint32_t>(0) });
				if (meshHasCullOutput) {
					auto staged = builder.encodeLoad(u32Type, builder.encodeAccessChain(stagedIndexPointer,
						meshCullStagingVariable, { index }));
					auto existing = builder.encodeOp(SPIRV::Opcode::INotEqual, boolType,
						{ staged, builder.declareConstantScalar<uint32_t>(0) });
					beyond = builder.encodeOp(SPIRV::Opcode::Select, boolType,
						{ beyond, builder.declareConstantScalar<bool>(true), existing });
				}
				builder.encodeStore(pointer, beyond);
			};
			if (meshMaxPrimitives <= 16 / meshIndicesPerPrimitive) {
				for (uint32_t primitive = 0; primitive < meshMaxPrimitives; ++primitive) {
					writePrimitive(builder.declareConstantScalar<uint32_t>(primitive), [&](uint32_t component) {
						return builder.declareConstantScalar<uint32_t>(primitive * meshIndicesPerPrimitive + component);
					});
				}
			} else {
				auto counter = builder.addFunctionVariable(builder.declareType(SPIRV::Type(SPIRV::Type::PointerTag {},
					SPIRV::StorageClass::Function, u32Type, 8)));
				auto header = builder.reserveResultID();
				auto body = builder.reserveResultID();
				auto advance = builder.reserveResultID();
				auto merge = builder.reserveResultID();
				builder.encodeStore(counter, builder.declareConstantScalar<uint32_t>(0));
				builder.encodeBranch(header);
				builder.insertLabel(header);
				auto index = builder.encodeLoad(u32Type, counter);
				auto more = builder.encodeOp(SPIRV::Opcode::ULessThan, boolType,
					{ index, builder.declareConstantScalar<uint32_t>(meshMaxPrimitives) });
				builder.encodeLoopMerge(merge, advance);
				builder.encodeBranchConditional(more, body, merge);
				builder.insertLabel(body);
				auto base = meshIndicesPerPrimitive == 1 ? index : builder.encodeArithBinop(SPIRV::Opcode::IMul, u32Type,
					index, builder.declareConstantScalar<uint32_t>(meshIndicesPerPrimitive));
				writePrimitive(index, [&](uint32_t component) {
					return component == 0 ? base : builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type,
						base, builder.declareConstantScalar<uint32_t>(component));
				});
				builder.encodeBranch(advance);
				builder.insertLabel(advance);
				auto next = builder.encodeArithBinop(SPIRV::Opcode::IAdd, u32Type,
					index, builder.declareConstantScalar<uint32_t>(1));
				builder.encodeStore(counter, next);
				builder.encodeBranch(header);
				builder.insertLabel(merge);
			}
			builder.encodeBranch(returnLabel);
			builder.insertLabel(returnLabel);
			builder.encodeReturn();
		}
	}

	for (auto label: unreachableMerges) {
		builder.insertLabel(label);
		builder.encodeUnreachable();
	}

	for (const auto& [operand, type]: pointerPhiOperands) {
		auto id = builder.lookupResultID(reinterpret_cast<uintptr_t>(operand));
		if (builder.lookupResultType(id) != type) {
			throw ImpossibleResultID("pointer PHI operand is not a physical buffer address");
		}
	}

	builder.endFunction();
	if (ordered) {
		builder.beginFunction(entryFunction.id);
		// The interlock orders execution. The barriers make the previous fragment's writes visible.
		const auto scope = builder.memoryScope(5); // QueueFamily
		constexpr uint32_t memory = 0x40 | 0x800; // UniformMemory | ImageMemory
		builder.encodeOpWithoutResult(SPIRV::Opcode::BeginInvocationInterlockEXT, {});
		builder.encodeOpWithoutResult(SPIRV::Opcode::MemoryBarrier,
			{ scope, builder.declareConstantScalar<uint32_t>(builder.memorySemantics(memory | 0x2)) });
		builder.encodeFunctionCall(voidType, funcID.id);
		builder.encodeOpWithoutResult(SPIRV::Opcode::MemoryBarrier,
			{ scope, builder.declareConstantScalar<uint32_t>(builder.memorySemantics(memory | 0x4)) });
		builder.encodeOpWithoutResult(SPIRV::Opcode::EndInvocationInterlockEXT, {});
		builder.encodeReturn();
		builder.endFunction();
	}
	for (const auto& [key, function]: tileImageAccess) {
		auto sampledType = builder.reverseLookupType(key.first)->targetType;
		auto texelType = builder.declareType(SPIRV::Type(SPIRV::Type::VectorTag {}, 4, sampledType));
		emitTileImageAccess(builder, function, tileCoordinateType, texelType, key.second);
	}
};

namespace {

struct FunctionListEntry {
	Iridium::AIR::Function::Type type;
	std::string name;
	const void* bitcode;
	size_t bitcodeSize;
};

struct MetalLibraryContents {
	std::vector<FunctionListEntry> functions;
	Iridium::LibraryInfo info;
};

void readNameList(Iridium::ByteReader reader, std::vector<std::string>& names) {
	auto count = reader.readIntegerLE<uint32_t>();
	for (uint32_t i = 0; i < count; ++i) {
		auto groupSize = reader.readIntegerLE<uint32_t>();
		if (groupSize < sizeof(uint32_t)) {
			throw std::runtime_error("Invalid Metal library name-list entry size");
		}
		auto group = reader.subrange(groupSize - sizeof(uint32_t));
		std::string name;
		while (group.remainingSize() >= 4) {
			auto tag = group.readString(4);
			if (tag == "ENDT") break;
			auto tagSize = group.readIntegerLE<uint16_t>();
			auto payload = group.subrange(tagSize);
			if (tag == "NAME") name = std::string(payload.readVariableString());
		}
		if (!name.empty()) names.push_back(std::move(name));
	}
}

void readDynamicInfo(Iridium::ByteReader reader, Iridium::LibraryInfo& info) {
	while (reader.remainingSize() >= 4) {
		auto tag = reader.readString(4);
		if (tag == "ENDT") break;
		auto tagSize = reader.readIntegerLE<uint16_t>();
		auto payload = reader.subrange(tagSize);
		if (tag == "NAME") info.installName = std::string(payload.readVariableString());
		else if (tag == "DYNL") info.dependencies.emplace_back(payload.readVariableString());
	}
}

// The functions a Metal library lists, with their bitcode.
MetalLibraryContents readMetalLibrary(const void* data, size_t size) {
	using namespace Iridium;
	using Iridium::AIR::Function;
	if (!data) {
		throw std::runtime_error("Metal library data is null");
	}
	ByteReader reader(data, size);

	// the header has a minimum length of 88 bytes
	if (size < 88) {
		throw std::runtime_error("Metal library size too small");
	}

	if (reader.readString(4) != "MTLB") {
		throw std::runtime_error("Invalid Metal library magic");
	}

	reader.seek(4);

	auto platformID = reader.readIntegerLE<uint16_t>();
	auto fileMajor = reader.readIntegerLE<uint16_t>();
	auto fileMinor = reader.readIntegerLE<uint16_t>();
	auto libType = reader.readIntegerLE<uint8_t>();
	auto targetOS = reader.readIntegerLE<uint8_t>();
	auto osMajor = reader.readIntegerLE<uint16_t>();
	auto osMinor = reader.readIntegerLE<uint16_t>();
	auto fileSize = reader.readIntegerLE<uint64_t>();
	auto funcListOffset = reader.readIntegerLE<uint64_t>();
	auto funcListSize = reader.readIntegerLE<uint64_t>();
	auto pubMetaOffset = reader.readIntegerLE<uint64_t>();
	auto pubMetaSize = reader.readIntegerLE<uint64_t>();
	auto privMetaOffset = reader.readIntegerLE<uint64_t>();
	auto privMetaSize = reader.readIntegerLE<uint64_t>();
	auto bcOffset = reader.readIntegerLE<uint64_t>();
	auto bcSize = reader.readIntegerLE<uint64_t>();

	// Bytes after the size the header gives are allowed: padding, or the rest of the file this is a slice of.
	if (fileSize > size) {
		throw std::runtime_error("Metal library is shorter than the size in its header");
	}
	auto checkedRange = [fileSize](uint64_t offset, uint64_t length, const char* what) {
		if (offset > fileSize || length > fileSize - offset) {
			throw std::runtime_error(std::string("Metal library ") + what + " range is outside the file");
		}
	};
	if (funcListSize > UINT64_MAX - sizeof(uint32_t)) {
		throw std::runtime_error("Metal library function list size overflows");
	}
	const uint64_t functionRegionSize = funcListSize + sizeof(uint32_t);
	checkedRange(funcListOffset, functionRegionSize, "function list");
	checkedRange(pubMetaOffset, pubMetaSize, "public metadata");
	checkedRange(privMetaOffset, privMetaSize, "private metadata");
	checkedRange(bcOffset, bcSize, "bitcode");
	ByteReader functions(static_cast<const char*>(data) + static_cast<size_t>(funcListOffset),
		static_cast<size_t>(functionRegionSize));

	auto funcEntryCount = functions.readIntegerLE<uint32_t>();
	TranslationBudget::currentBytes(uint64_t(funcEntryCount) * sizeof(FunctionListEntry),
		"Metal library function table");

	MetalLibraryContents contents;
	contents.info.dynamic = libType == 2;

	for (size_t i = 0; i < funcEntryCount; ++i) {
		TranslationBudget::currentStep("Metal library function table");
		auto tagGroupSize = functions.readIntegerLE<uint32_t>();
		// for some reason, the tag group size includes the size itself, but tag sizes do *not* include the tag headers
		if (tagGroupSize < sizeof(uint32_t)) {
			throw std::runtime_error("Metal library function tag group is smaller than its header");
		}
		auto subreader = functions.subrange(tagGroupSize - sizeof(uint32_t));

		Function::Type funcType = Function::Type::Unqualified;
		std::string funcName;
		const void* bitcode = nullptr;
		size_t bitcodeSize = 0;
		uint64_t funcBCOffset = 0;
		bool hasBitcodeOffset = false;
		bool ended = false;

		while (subreader.remainingSize() >= 4) {
			TranslationBudget::currentStep("Metal library function tags");
			auto tagName = subreader.readString(4);

			if (tagName == "ENDT") {
				ended = true;
				break;
			}

			auto tagSize = subreader.readIntegerLE<uint16_t>();
			auto tag = subreader.subrange(tagSize);

			if (tagName == "NAME") {
				funcName = tag.readVariableString();
			} else if (tagName == "MDSZ") {
				bitcodeSize = tag.readIntegerLE<uint64_t>();
			} else if (tagName == "TYPE") {
				funcType = static_cast<Function::Type>(tag.readIntegerLE<uint8_t>());
			} else if (tagName == "OFFT") {
				auto funcPubMetaOffset = tag.readIntegerLE<uint64_t>();
				auto funcPrivMetaOffset = tag.readIntegerLE<uint64_t>();
				funcBCOffset = tag.readIntegerLE<uint64_t>();
				(void)funcPubMetaOffset;
				(void)funcPrivMetaOffset;
				hasBitcodeOffset = true;
			}
		}
		if (!ended) {
			throw std::runtime_error("Metal library function tags have no terminator");
		}
		if (hasBitcodeOffset) {
			if (funcBCOffset > bcSize) {
				throw std::runtime_error("Metal library function bitcode offset is outside the bitcode section");
			}
			bitcode = static_cast<const char*>(data) + static_cast<size_t>(bcOffset + funcBCOffset);
		}
		if (bitcodeSize > bcSize - funcBCOffset) {
			throw std::runtime_error("Metal library function bitcode size is outside the bitcode section");
		}

		if (bitcodeSize == 0 && bitcode != nullptr) {
			const uint8_t* bc = reinterpret_cast<const uint8_t*>(bitcode);
			if (funcBCOffset < bcSize && (bcSize - funcBCOffset) >= 20) {
				if (bc[0] == 0xde && bc[1] == 0xc0 && bc[2] == 0x17 && bc[3] == 0x0b) {
					uint32_t wrappedOffset = Iridium::readIntegerLE<uint32_t>(bc + 8);
					uint32_t wrappedSize = Iridium::readIntegerLE<uint32_t>(bc + 12);
					if (wrappedOffset > bcSize - funcBCOffset
						|| wrappedSize > bcSize - funcBCOffset - wrappedOffset) {
						throw std::runtime_error("Metal library wrapped bitcode range is outside the bitcode section");
					}
					bitcodeSize = static_cast<size_t>(wrappedOffset) + static_cast<size_t>(wrappedSize);
				}
			}
			if (bitcodeSize == 0 && funcBCOffset < bcSize) {
				bitcodeSize = bcSize - funcBCOffset;
			}
		}

		contents.functions.push_back(FunctionListEntry { funcType, funcName, bitcode, bitcodeSize });
		if (contents.info.dynamic && funcType == Function::Type::Unqualified) {
			contents.info.exports.push_back(funcName);
		}
	}

	reader.seek(static_cast<size_t>(funcListOffset) + functions.offset());

	const uint64_t functionListEnd = funcListOffset + funcListSize;
	uint64_t extensionEnd = bcOffset;
	for (uint64_t section: { pubMetaOffset, privMetaOffset, bcOffset }) {
		if (section >= functionListEnd) {
			extensionEnd = std::min(extensionEnd, section);
		}
	}
	if (extensionEnd < reader.offset()) {
		throw std::runtime_error("Invalid Metal library metadata offset");
	}
	auto metadata = reader.subrange(extensionEnd - reader.offset());
	auto extendedInfo = contents.info;
	bool validExtension = false;
	try {
		while (metadata.remainingSize() >= 4) {
			auto tag = metadata.readString(4);
			if (tag == "ENDT") {
				validExtension = true;
				break;
			}
			if (metadata.remainingSize() < sizeof(uint16_t)) break;
			auto tagSize = metadata.readIntegerLE<uint16_t>();
			if (tagSize > metadata.remainingSize()) break;
			auto tagPayload = metadata.subrange(tagSize);
			if ((tag == "HDYN" || tag == "ILST") && tagSize == 16) {
				auto offset = tagPayload.readIntegerLE<uint64_t>();
				auto length = tagPayload.readIntegerLE<uint64_t>();
				ByteReader payload(data, size);
				payload.seek(offset);
				auto range = payload.subrange(length);
				if (tag == "HDYN") readDynamicInfo(range, extendedInfo);
				else readNameList(range, extendedInfo.imports);
			}
		}
	} catch (const std::exception&) {
		validExtension = false;
	}
	if (validExtension) contents.info = std::move(extendedInfo);

	return contents;
}

std::vector<FunctionListEntry> readFunctionList(const void* data, size_t size) {
	return readMetalLibrary(data, size).functions;
}

bool isEntryFunction(Iridium::AIR::Function::Type type) {
	using Type = Iridium::AIR::Function::Type;
	return type == Type::Vertex || type == Type::Fragment || type == Type::Kernel
		|| type == Type::Mesh || type == Type::Object;
}

}

bool Iridium::inspect(const void* inputData, size_t inputSize, LibraryInfo& info, std::string* errorMessage) {
	try {
		info = readMetalLibrary(inputData, inputSize).info;
		return true;
	} catch (const std::exception& error) {
		if (errorMessage) *errorMessage = error.what();
		info = {};
		return false;
	}
}

Iridium::AIR::LinkableFunction Iridium::AIR::stitchableBitcode(const LinkedFunction& function) {
	for (const auto& entry: readFunctionList(function.libraryData, function.librarySize)) {
		if (entry.name == function.name && entry.type == Function::Type::Visible && entry.bitcode && entry.bitcodeSize)
			return { static_cast<uint8_t>(entry.type), entry.bitcode, entry.bitcodeSize };
	}
	throw std::invalid_argument("No visible AIR function named " + function.name);
}

// Graphics, mesh and kernel functions are entry points. The others (visible functions, among them) are linked
// into the entry functions that call them, so they are known before any entry function is made.
Iridium::AIR::Library::Library(const void* data, size_t size, const std::string* entryName) {
	auto contents = readMetalLibrary(data, size);
	auto& entries = contents.functions;
	_link.imports.insert(contents.info.imports.begin(), contents.info.imports.end());
	for (auto& entry: entries) {
		if (isEntryFunction(entry.type)) {
			continue;
		}
		if (!entry.bitcode || entry.bitcodeSize == 0) {
			throw std::runtime_error("Function " + entry.name + " has no bitcode");
		}
		_link.linkable.try_emplace(entry.name, LinkableFunction { static_cast<uint8_t>(entry.type), entry.bitcode, entry.bitcodeSize });
		if (!entryName && entry.type == Function::Type::Visible) {
			_outputInfo.functionInfos[entry.name].type = FunctionType::Visible;
		}
	}
	for (auto& entry: entries) {
		if (isEntryFunction(entry.type) && (!entryName || entry.name == *entryName)) {
			_functions.try_emplace(entry.name, entry.type, entry.name, entry.bitcode, entry.bitcodeSize, &_link);
		}
	}
	if (entryName && _functions.empty()) throw std::runtime_error("The library has no entry function " + *entryName);
};

Iridium::AIR::Library::Library(const void* data, size_t size, const std::string& entryName, const std::vector<LinkedFunction>& linked) {
	auto contents = readMetalLibrary(data, size);
	auto& entries = contents.functions;
	_link.imports.insert(contents.info.imports.begin(), contents.info.imports.end());
	for (auto& entry: entries) {
		if (!isEntryFunction(entry.type) && entry.bitcode && entry.bitcodeSize) {
			_link.linkable.try_emplace(entry.name, LinkableFunction { static_cast<uint8_t>(entry.type), entry.bitcode, entry.bitcodeSize });
		}
	}
	// a linked function takes the place of a function of the library of the same name
	std::unordered_map<const void*, std::vector<FunctionListEntry>> libraries;
	for (auto& function: linked) {
		if (function.stitchedBitcode) {
			_link.linkable[function.name] = { static_cast<uint8_t>(Function::Type::Visible), function.libraryData, function.librarySize };
			_candidates.insert(function.name);
			continue;
		}
		auto [it, inserted] = libraries.try_emplace(function.libraryData);
		if (inserted) {
			it->second = readFunctionList(function.libraryData, function.librarySize);
		}
		auto found = std::find_if(it->second.begin(), it->second.end(), [&](const FunctionListEntry& entry) {
			return entry.name == function.name;
		});
		const auto linkedInfo = readMetalLibrary(function.libraryData, function.librarySize).info;
		const bool allowed = function.dynamicExport
			? linkedInfo.dynamic && std::find(linkedInfo.exports.begin(), linkedInfo.exports.end(), function.name) != linkedInfo.exports.end()
			: found != it->second.end() && found->type == Function::Type::Visible;
		if (found == it->second.end() || !allowed || !found->bitcode || !found->bitcodeSize) {
			throw std::runtime_error("The linked function " + function.name + " is not exported by its library");
		}
		_link.linkable[function.name] = LinkableFunction { static_cast<uint8_t>(found->type), found->bitcode, found->bitcodeSize };
		if (!function.dynamicExport) _candidates.insert(function.name);
	}
	// what a linked function calls directly may be in its own library
	for (auto& [data, entries]: libraries) {
		for (auto& entry: entries) {
			if (!isEntryFunction(entry.type) && entry.bitcode && entry.bitcodeSize) {
				_link.linkable.try_emplace(entry.name, LinkableFunction { static_cast<uint8_t>(entry.type), entry.bitcode, entry.bitcodeSize });
			}
		}
	}
	_link.candidates = &_candidates;
	for (auto& entry: entries) {
		if (entry.name == entryName && isEntryFunction(entry.type)) {
			_functions.try_emplace(entry.name, entry.type, entry.name, entry.bitcode, entry.bitcodeSize, &_link);
			return;
		}
	}
	throw std::runtime_error("The library has no entry function " + entryName);
};

const Iridium::AIR::Function* Iridium::AIR::Library::getFunction(const std::string& name) const {
	auto it = _functions.find(name);
	if (it == _functions.end()) {
		return nullptr;
	}
	return &it->second;
};

void Iridium::AIR::Library::buildModule(SPIRV::Builder& builder, OutputInfo& outputInfo,
	StageInRegionBinding regionBinding) {
	builder.requireCapability(SPIRV::Capability::Shader);
	builder.requireCapability(SPIRV::Capability::PhysicalStorageBufferAddresses);
	builder.setAddressingModel(SPIRV::AddressingModel::PhysicalStorageBuffer64);
	// A SPIR-V module has one memory model, including its ordinary entry points.
	const bool ordered = std::any_of(_functions.begin(), _functions.end(), [](const auto& entry) {
		return entry.second.usesRasterOrderGroups();
	});
	builder.setMemoryModel(ordered ? SPIRV::MemoryModel::Vulkan : SPIRV::MemoryModel::GLSL450);
	builder.setVersion(1, 5);

	for (auto& [name, func]: _functions) {
		try {
			func.analyze(builder, _outputInfo, regionBinding);
		} catch (const std::exception& error) {
			throw std::runtime_error("function " + name + ": " + error.what());
		}
	}

	outputInfo = _outputInfo;
};
