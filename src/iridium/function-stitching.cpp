// Copyright (C) 2026 Lubos Dolezel

#include <iridium/function-stitching.hpp>
#include <iridium/function-stitching.private.hpp>
#include <iridium/translation-budget.hpp>

#include <algorithm>
#include <limits>
#include <queue>
#include <stdexcept>
#include <unordered_set>

namespace {
	using namespace Iridium;
	namespace LLVM = Iridium::DynamicLLVM;

	std::vector<LLVMValueRef> operands(LLVMValueRef node) {
		if (!node || !LLVM::LLVMIsAMDNode(node)) return {};
		std::vector<LLVMValueRef> values(LLVM::LLVMGetMDNodeNumOperands(node));
		if (!values.empty()) LLVM::LLVMGetMDNodeOperands(node, values.data());
		return values;
	}

	std::string string(LLVMValueRef value) {
		if (!value || !LLVM::LLVMIsAMDString(value)) return {};
		unsigned length = 0;
		const char* data = LLVM::LLVMGetMDString(value, &length);
		return std::string(data, length);
	}

	unsigned integer(LLVMValueRef value) {
		if (!value || LLVM::LLVMGetValueKind(value) != LLVMConstantIntValueKind)
			throw std::invalid_argument("Invalid integer in AIR stitching metadata");
		auto number = LLVM::LLVMConstIntGetZExtValue(value);
		if (number > std::numeric_limits<unsigned>::max())
			throw std::invalid_argument("Invalid integer in AIR stitching metadata");
		return static_cast<unsigned>(number);
	}

	std::string stitchingType(LLVMValueRef value, unsigned depth = 0) {
		TranslationBudget::currentStep("stitching type");
		if (depth == 32) throw std::invalid_argument("AIR stitching type nesting is too deep");
		auto type = operands(value);
		if (type.size() < 4) throw std::invalid_argument("Missing AIR stitching type");
		auto kind = string(type[0]);
		if (kind.size() < 10 || kind.compare(0, 4, "air.") || kind.compare(kind.size() - 5, 5, "_type"))
			throw std::invalid_argument("Invalid AIR stitching type " + kind);
		std::string name = kind.substr(4, kind.size() - 9);
		if (kind == "air.vector_type" && type.size() == 6) {
			name = stitchingType(type[4], depth + 1) + std::to_string(integer(type[5]));
		} else if ((kind == "air.pointer_type" || kind == "air.lvalue_reference_type") && type.size() == 5) {
			name = stitchingType(type[4], depth + 1) + (kind == "air.pointer_type" ? "*" : "&");
		} else if (kind == "air.struct_type" && type.size() >= 6) {
			// Pointee types are erased in LLVM. Keep the record layout when comparing pointers.
			name = string(type[4]) + " {";
			for (auto member: operands(type[5])) {
				auto field = operands(member);
				if (field.size() < 5 || string(field[0]) != "air.record_field")
					throw std::invalid_argument("Invalid field in AIR stitching type");
				if (name.back() != '{') name += ", ";
				name += stitchingType(field[3], depth + 1) + " " + string(field[4])
					+ " at " + std::to_string(integer(field[1]));
			}
			name += "} (" + std::to_string(integer(type[1])) + " bytes, align " + std::to_string(integer(type[2])) + ")";
		} else if (kind.compare(0, 12, "air.texture_") == 0 && type.size() >= 6) {
			name += "<" + stitchingType(type[4], depth + 1) + ", " + string(type[5]) + ">";
		}
		for (auto qualifier: operands(type[3])) {
			auto item = operands(qualifier);
			if (item.size() != 2 || string(item[0]) != "air.address_space") continue;
			switch (integer(item[1])) {
				case 1: name = "device " + name; break;
				case 2: name = "constant " + name; break;
				case 3: name = "threadgroup " + name; break;
				default: name = "address space " + std::to_string(integer(item[1])) + " " + name; break;
			}
		}
		return name;
	}

	struct Signature {
		std::string result;
		std::vector<std::string> arguments;
	};

	Signature signature(LLVMModuleRef module, LLVMValueRef function) {
		// QUIRK: Stitchable AIR functions carry the source types in air.stitching_info.
		// Evidence: stitch-3.0.metallib and stitch-3.2.metallib. Test: function-stitching.
		const char* name = "air.visible";
		std::vector<LLVMValueRef> entries(LLVM::LLVMGetNamedMetadataNumOperands(module, name));
		if (!entries.empty()) LLVM::LLVMGetNamedMetadataOperands(module, name, entries.data());
		for (auto entry: entries) {
			auto visible = operands(entry);
			if (visible.size() < 4 || visible[0] != function) continue;
			auto info = operands(visible[3]);
			if (info.size() != LLVM::LLVMCountParams(function) + 2 || string(info[0]) != "air.stitching_info") continue;
			auto readType = [](LLVMValueRef node) -> std::string {
				auto description = operands(node);
				if (description.size() < 2 || string(description[0]) != "air.stitching_type")
					throw std::invalid_argument("Invalid AIR stitching type description");
				return stitchingType(description[1]);
			};
			Signature result { info[1] ? readType(info[1]) : "void", {} };
			for (size_t i = 2; i < info.size(); ++i) {
				auto argument = operands(info[i]);
				if (argument.size() < 2 || string(argument[0]) != "air.stitching_argument")
					throw std::invalid_argument("Invalid AIR stitching argument description");
				result.arguments.push_back(readType(argument[1]));
			}
			return result;
		}
		throw std::invalid_argument("Function has no AIR stitching signature");
	}

	struct Callee {
		LLVMValueRef function;
		Signature signature;
	};

	std::vector<uint8_t> stitch(const Iridium::StitchingGraph& graph,
		const std::unordered_map<std::string, AIR::LinkableFunction>& functions) {
		if (graph.name.empty() || graph.name.find('\0') != std::string::npos)
			throw std::invalid_argument("A stitched function needs a name");
		if (graph.output && *graph.output >= graph.nodes.size())
			throw std::invalid_argument("The output node is outside the graph");

		LLVMSupport::Context context(LLVM::LLVMContextCreate(), LLVM::LLVMContextDispose);
		LLVM::LLVMContextSetDiagnosticHandler(context.get(), [](LLVMDiagnosticInfoRef, void*) {}, nullptr);
		LLVMSupport::Module module(LLVM::LLVMModuleCreateWithNameInContext("stitched", context.get()), LLVM::LLVMDisposeModule);
		struct InputModule {
			const AIR::LinkableFunction& code;
			std::vector<const std::string*> names;
		};
		std::vector<InputModule> modules;
		std::unordered_map<const void*, size_t> moduleIndices;
		std::unordered_set<std::string> seen;
		for (const auto& node: graph.nodes) {
			if (!seen.insert(node.name).second) continue;
			auto found = functions.find(node.name);
			if (found == functions.end()) throw std::invalid_argument("Unknown function " + node.name);

			const auto& code = found->second;
			auto [moduleIndex, added] = moduleIndices.emplace(code.bitcode, modules.size());
			if (added) modules.push_back({ code, {} });
			modules[moduleIndex->second].names.push_back(&node.name);
		}

		std::unordered_map<std::string, Callee> callees;
		for (const auto& source: modules) {
			const auto& code = source.code;
			TranslationBudget::currentBytes(code.bitcodeSize, "stitchable AIR function");
			LLVMSupport::MemoryBuffer bytes(LLVM::LLVMCreateMemoryBufferWithMemoryRange(
				static_cast<const char*>(code.bitcode), code.bitcodeSize, "", false), LLVM::LLVMDisposeMemoryBuffer);
			LLVMModuleRef parsed = nullptr;
			if (LLVM::LLVMParseBitcodeInContext2(context.get(), bytes.get(), &parsed))
				throw std::invalid_argument("Could not read the AIR of " + *source.names.front());
			LLVMSupport::Module input(parsed, LLVM::LLVMDisposeModule);
			if (callees.empty()) {
				LLVM::LLVMSetTarget(module.get(), LLVM::LLVMGetTarget(parsed));
				LLVM::LLVMSetDataLayout(module.get(), LLVM::LLVMGetDataLayoutStr(parsed));
			}

			// The values given to function constants are not part of the AIR, so the call would see zeros.
			if (LLVM::LLVMGetNamedMetadataNumOperands(parsed, "air.function_constants"))
				throw std::invalid_argument("The function " + *source.names.front() +
					" uses function constants, which stitching does not support");

			// A temporary symbol preserves the selected definition when two graphs call the same function.
			std::vector<std::string> symbols;
			for (const auto* name: source.names) {
				auto function = LLVM::LLVMGetNamedFunction(parsed, name->c_str());
				if (!function || LLVM::LLVMIsDeclaration(function))
					throw std::invalid_argument("Missing definition of " + *name);
				Signature types;
				try {
					types = signature(parsed, function);
				} catch (const std::exception& error) {
					throw std::invalid_argument(*name + ": " + error.what());
				}

				std::string symbol = "indium.stitch." + std::to_string(callees.size());
				while (symbol == graph.name || LLVM::LLVMGetNamedFunction(parsed, symbol.c_str())
					|| LLVM::LLVMGetNamedFunction(module.get(), symbol.c_str())) symbol += ".";
				LLVM::LLVMSetValueName2(function, symbol.data(), symbol.size());
				size_t nameLength = 0;
				const char* assignedName = LLVM::LLVMGetValueName2(function, &nameLength);
				symbols.emplace_back(assignedName, nameLength);
				LLVM::LLVMSetLinkage(function, LLVMExternalLinkage);
				callees.emplace(*name, Callee { nullptr, std::move(types) });
			}
			if (LLVM::LLVMLinkModules2(module.get(), input.release()))
				throw std::invalid_argument("Could not link the AIR of " + *source.names.front());
			for (size_t i = 0; i < source.names.size(); ++i) {
				auto function = LLVM::LLVMGetNamedFunction(module.get(), symbols[i].c_str());
				if (!function || LLVM::LLVMIsDeclaration(function))
					throw std::invalid_argument("Linking discarded the AIR of " + *source.names[i]);
				LLVM::LLVMSetLinkage(function, LLVMInternalLinkage);
				callees.at(*source.names[i]).function = function;
			}
		}

		std::vector<size_t> waiting(graph.nodes.size(), 0);
		std::vector<std::vector<size_t>> successors(graph.nodes.size());
		std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
		for (size_t i = 0; i < graph.nodes.size(); ++i) {
			const auto& node = graph.nodes[i];
			auto dependOn = [&](size_t dependency) {
				if (dependency >= graph.nodes.size())
					throw std::invalid_argument("Dependency of " + node.name + " is outside the graph");
				successors[dependency].push_back(i);
				++waiting[i];
			};
			for (const auto& argument: node.arguments) {
				if (auto result = std::get_if<Iridium::StitchingResult>(&argument)) dependOn(result->nodeIndex);
			}
			for (size_t dependency: node.controlDependencies) dependOn(dependency);
			if (waiting[i] == 0) ready.push(i);
		}
		// When several calls are ready, preserve the order of the graph's nodes.
		std::vector<size_t> order;
		while (!ready.empty()) {
			auto index = ready.top();
			ready.pop();
			order.push_back(index);
			for (size_t next: successors[index]) {
				if (--waiting[next] == 0) ready.push(next);
			}
		}
		if (order.size() != graph.nodes.size())
			throw std::invalid_argument("Cycle in function dependencies");

		std::vector<LLVMTypeRef> inputTypes;
		std::vector<std::string> inputNames;
		size_t argumentCount = 0;
		for (const auto& node: graph.nodes) argumentCount += node.arguments.size();
		for (size_t index: order) {
			const auto& node = graph.nodes[index];
			const auto& callee = callees.at(node.name);
			if (node.arguments.size() != callee.signature.arguments.size())
				throw std::invalid_argument(node.name + " takes " + std::to_string(callee.signature.arguments.size())
					+ " arguments, got " + std::to_string(node.arguments.size()));
			for (size_t j = 0; j < node.arguments.size(); ++j) {
				const auto& expected = callee.signature.arguments[j];
				auto expectedType = LLVM::LLVMTypeOf(LLVM::LLVMGetParam(callee.function, j));
				std::string actual;
				LLVMTypeRef actualType = nullptr;
				if (auto input = std::get_if<Iridium::StitchingInput>(&node.arguments[j])) {
					size_t i = input->argumentIndex;
					if (i >= argumentCount || i >= std::numeric_limits<unsigned>::max()) {
						// More indices than argument uses cannot form a contiguous signature.
						throw std::invalid_argument("Missing argument index before " + std::to_string(i));
					}
					if (i >= inputTypes.size()) {
						inputTypes.resize(i + 1);
						inputNames.resize(i + 1);
					}
					if (!inputTypes[i]) {
						inputTypes[i] = expectedType;
						inputNames[i] = expected;
					}
					actual = inputNames[i];
					actualType = inputTypes[i];
				} else {
					const auto& source = callees.at(graph.nodes[std::get<Iridium::StitchingResult>(node.arguments[j]).nodeIndex].name);
					actual = source.signature.result;
					actualType = LLVM::LLVMGetReturnType(LLVM::LLVMGlobalGetValueType(source.function));
				}
				if (actual != expected || actualType != expectedType)
					throw std::invalid_argument(node.name + " argument " + std::to_string(j) + " expects " + expected + ", got " + actual);
			}
		}
		for (size_t i = 0; i < inputTypes.size(); ++i)
			if (!inputTypes[i]) throw std::invalid_argument("Missing argument index " + std::to_string(i));

		auto returnType = graph.output ? LLVM::LLVMGetReturnType(LLVM::LLVMGlobalGetValueType(callees.at(graph.nodes[*graph.output].name).function))
			: LLVM::LLVMVoidTypeInContext(context.get());
		if (LLVM::LLVMGetNamedFunction(module.get(), graph.name.c_str()))
			throw std::invalid_argument("Stitched function name conflicts with an AIR symbol");
		auto type = LLVM::LLVMFunctionType(returnType, inputTypes.data(), inputTypes.size(), false);
		auto wrapper = LLVM::LLVMAddFunction(module.get(), graph.name.c_str(), type);
		if (graph.alwaysInline) {
			auto kind = LLVM::LLVMGetEnumAttributeKindForName("alwaysinline", 12);
			auto attribute = LLVM::LLVMCreateEnumAttribute(context.get(), kind, 0);
			LLVM::LLVMAddAttributeAtIndex(wrapper, LLVMAttributeFunctionIndex, attribute);
		}
		auto block = LLVM::LLVMAppendBasicBlockInContext(context.get(), wrapper, "entry");
		std::unique_ptr<LLVMOpaqueBuilder, void(*)(LLVMBuilderRef)> builder(LLVM::LLVMCreateBuilderInContext(context.get()),
			[](LLVMBuilderRef value) { LLVM::LLVMDisposeBuilder(value); });
		LLVM::LLVMPositionBuilderAtEnd(builder.get(), block);
		std::vector<LLVMValueRef> results(graph.nodes.size());
		for (size_t index: order) {
			const auto& node = graph.nodes[index];
			auto function = callees.at(node.name).function;
			std::vector<LLVMValueRef> arguments;
			for (const auto& argument: node.arguments) {
				if (auto input = std::get_if<Iridium::StitchingInput>(&argument))
					arguments.push_back(LLVM::LLVMGetParam(wrapper, input->argumentIndex));
				else
					arguments.push_back(results[std::get<Iridium::StitchingResult>(argument).nodeIndex]);
			}
			results[index] = LLVM::LLVMBuildCall2(builder.get(), LLVM::LLVMGlobalGetValueType(function), function, arguments.data(),
				arguments.size(), "");
			LLVM::LLVMSetInstructionCallConv(results[index], LLVM::LLVMGetFunctionCallConv(function));
		}
		if (LLVM::LLVMGetTypeKind(returnType) == LLVMVoidTypeKind) LLVM::LLVMBuildRetVoid(builder.get());
		else LLVM::LLVMBuildRet(builder.get(), results[*graph.output]);

		LLVMSupport::MemoryBuffer bitcode(LLVM::LLVMWriteBitcodeToMemoryBuffer(module.get()), LLVM::LLVMDisposeMemoryBuffer);
		auto start = reinterpret_cast<const uint8_t*>(LLVM::LLVMGetBufferStart(bitcode.get()));
		auto size = LLVM::LLVMGetBufferSize(bitcode.get());
		TranslationBudget::currentOutput(size, "stitched AIR");
		return { start, start + size };
	}
}

Iridium::StitchedAIR Iridium::stitchAIR(const std::vector<LinkedFunction>& functions,
	const std::vector<Iridium::StitchingGraph>& graphs) {
	TranslationLimits limits;
	TranslationBudget budget(limits);
	TranslationBudget::Current current(budget);
	std::unordered_map<std::string, AIR::LinkableFunction> inputs;
	for (const auto& function: functions) {
		if (!inputs.emplace(function.name, AIR::stitchableBitcode(function)).second)
			throw std::invalid_argument("Duplicate stitching function " + function.name);
	}
	StitchedAIR result;
	for (const auto& graph: graphs) {
		budget.step("stitching graph", graph.nodes.size() + 1);
		if (result.count(graph.name)) throw std::invalid_argument("Duplicate graph name " + graph.name);
		try {
			result.emplace(graph.name, stitch(graph, inputs));
		} catch (const std::exception& error) {
			throw std::invalid_argument("Graph " + graph.name + ": " + error.what());
		}
	}
	return result;
}

