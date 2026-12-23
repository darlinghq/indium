// Copyright (C) 2026 Lubos Dolezel
//
// A structure that holds a texture, sampler or buffer pointer (for example a texture paired with its sampler, built by
// a helper and taken apart by its caller once the helper is inlined) has no SPIR-V composite form. Each member read
// from such a structure is translated as the value that was inserted there. This authors modules through LLVM's C API
// (nothing here comes from compiler output) and checks that members are followed through insertvalue chains, nested
// structures, overwritten members and extractvalue of a member structure, and that a structure that can't be followed
// (merged in a phi) still fails with an error instead of crashing.

#include "../../src/iridium/air.cpp"
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <llvm-c/BitWriter.h>

namespace {

struct Module {
	LLVMContextRef c;
	LLVMModuleRef m;
	LLVMBuilderRef b;
	LLVMTypeRef i32, ptr, voidType;
	LLVMValueRef kernel;

	Module() {
		c = LLVMContextCreate();
		m = LLVMModuleCreateWithNameInContext("authored-aggregates", c);
		b = LLVMCreateBuilderInContext(c);
		i32 = LLVMInt32TypeInContext(c);
		ptr = LLVMPointerTypeInContext(c, 1);
		voidType = LLVMVoidTypeInContext(c);
		kernel = LLVMAddFunction(m, "authoredKernel", LLVMFunctionType(voidType, &ptr, 1, 0));
		LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(c, kernel, "entry"));
	}
	~Module() {
		LLVMDisposeBuilder(b);
		LLVMDisposeModule(m);
		LLVMContextDispose(c);
	}

	LLVMMetadataRef str(const char* s) { return LLVMMDStringInContext2(c, s, std::strlen(s)); }
	LLVMMetadataRef number(int v) { return LLVMValueAsMetadata(LLVMConstInt(i32, v, 0)); }
	LLVMMetadataRef node(std::vector<LLVMMetadataRef> ops) { return LLVMMDNodeInContext2(c, ops.data(), ops.size()); }

	// ends the kernel (the builder is wherever the case left it) and returns the bitcode of the module
	LLVMMemoryBufferRef finish() {
		LLVMBuildRetVoid(b);
		auto arg = node({ number(0), str("air.buffer"), str("air.location_index"), number(0), number(1), str("air.read_write"),
			str("air.address_space"), number(1), str("air.arg_type_size"), number(4), str("air.arg_type_align_size"), number(4),
			str("air.arg_type_name"), str("int"), str("air.arg_name"), str("p") });
		auto root = node({ LLVMValueAsMetadata(kernel), node({}), node({ arg }) });
		LLVMAddNamedMetadataOperand(m, "air.kernel", LLVMMetadataAsValue(c, root));
		return LLVMWriteBitcodeToMemoryBuffer(m);
	}

	LLVMValueRef param() { return LLVMGetParam(kernel, 0); }
	LLVMValueRef constant(int v) { return LLVMConstInt(i32, v, 0); }
	LLVMValueRef gep(LLVMValueRef p, int index) {
		auto idx = constant(index);
		return LLVMBuildGEP2(b, i32, p, &idx, 1, "");
	}
	LLVMTypeRef structure(std::vector<LLVMTypeRef> members) { return LLVMStructTypeInContext(c, members.data(), members.size(), 0); }
	LLVMValueRef insert(LLVMValueRef aggregate, LLVMValueRef value, unsigned index) { return LLVMBuildInsertValue(b, aggregate, value, index, ""); }
	LLVMValueRef extract(LLVMValueRef aggregate, unsigned index) { return LLVMBuildExtractValue(b, aggregate, index, ""); }
};

struct Case {
	const char* what;
	std::function<void(Module&)> build;
	// the text the error has to contain; empty when the translation has to succeed
	const char* expected;
};

// returns the error of the translation, or "" when it succeeded
std::string translate(const Case& test) {
	Module module;
	test.build(module);
	auto bitcode = module.finish();
	std::string message;
	try {
		Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Kernel, "authoredKernel", LLVMGetBufferStart(bitcode), LLVMGetBufferSize(bitcode));
		Iridium::SPIRV::Builder b;
		b.setVersion(1, 5);
		b.requireCapability(Iridium::SPIRV::Capability::Shader);
		b.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
		b.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
		b.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
		Iridium::OutputInfo info;
		translated.analyze(b, info);
	} catch (const std::exception& e) {
		message = e.what();
	}
	LLVMDisposeMemoryBuffer(bitcode);
	return message;
}

}

int main() {
	if (!Iridium::DynamicLLVM::init()) {
		return 2;
	}

	std::vector<Case> cases {
		{ "a pointer and a value read back from the structure they were inserted into", [](Module& m) {
			auto type = m.structure({ m.ptr, m.i32 });
			auto s = m.insert(m.insert(LLVMGetUndef(type), m.param(), 0), m.constant(5), 1);
			LLVMBuildStore(m.b, m.extract(s, 1), m.extract(s, 0));
		}, "" },
		{ "a pointer inside a nested structure", [](Module& m) {
			auto inner = m.structure({ m.ptr });
			auto outer = m.structure({ inner, m.i32 });
			auto s = m.insert(LLVMGetUndef(outer), m.insert(LLVMGetUndef(inner), m.param(), 0), 0);
			auto q = LLVMBuildExtractValue(m.b, LLVMBuildExtractValue(m.b, s, 0, ""), 0, "");
			LLVMBuildStore(m.b, m.constant(1), q);
		}, "" },
		{ "a member structure extracted and then taken apart", [](Module& m) {
			auto inner = m.structure({ m.i32, m.ptr });
			auto outer = m.structure({ m.i32, inner });
			auto withInner = m.insert(LLVMGetUndef(inner), m.gep(m.param(), 2), 1);
			auto s = m.insert(m.insert(LLVMGetUndef(outer), m.constant(3), 0), withInner, 1);
			auto member = m.extract(s, 1);
			LLVMBuildStore(m.b, m.extract(s, 0), m.extract(member, 1));
		}, "" },
		{ "a member that was inserted twice reads the second value", [](Module& m) {
			auto type = m.structure({ m.ptr, m.ptr });
			auto first = m.insert(LLVMGetUndef(type), m.param(), 0);
			auto second = m.insert(m.insert(first, m.gep(m.param(), 4), 1), m.gep(m.param(), 1), 0);
			LLVMBuildStore(m.b, m.constant(2), m.extract(second, 0));
			LLVMBuildStore(m.b, m.constant(3), m.extract(second, 1));
		}, "" },
		{ "a member that was never inserted is undefined", [](Module& m) {
			auto type = m.structure({ m.ptr, m.i32 });
			auto s = m.insert(LLVMGetUndef(type), m.param(), 0);
			LLVMBuildStore(m.b, m.extract(s, 1), m.extract(s, 0));
		}, "" },
		{ "a structure merged in a phi", [](Module& m) {
			auto type = m.structure({ m.ptr, m.i32 });
			auto entry = LLVMGetInsertBlock(m.b);
			auto other = LLVMAppendBasicBlockInContext(m.c, m.kernel, "other");
			auto join = LLVMAppendBasicBlockInContext(m.c, m.kernel, "join");
			auto a = m.insert(LLVMGetUndef(type), m.param(), 0);
			auto cond = LLVMBuildICmp(m.b, LLVMIntEQ, LLVMBuildLoad2(m.b, m.i32, m.param(), ""), m.constant(0), "");
			LLVMBuildCondBr(m.b, cond, other, join);
			LLVMPositionBuilderAtEnd(m.b, other);
			auto b = m.insert(LLVMGetUndef(type), m.gep(m.param(), 1), 0);
			LLVMBuildBr(m.b, join);
			LLVMPositionBuilderAtEnd(m.b, join);
			auto phi = LLVMBuildPhi(m.b, type, "");
			LLVMValueRef values[] = { a, b };
			LLVMBasicBlockRef blocks[] = { entry, other };
			LLVMAddIncoming(phi, values, blocks, 2);
			LLVMBuildStore(m.b, m.constant(1), m.extract(phi, 0));
		}, "opaque pointer" },
	};

	int failures = 0;
	for (auto& test: cases) {
		auto message = translate(test);
		bool ok = test.expected[0] ? message.find(test.expected) != std::string::npos : message.empty();
		std::printf("%s: %s%s%s\n", ok ? "PASS" : "FAIL", test.what, message.empty() ? "" : " -> ", message.c_str());
		if (!ok) {
			++failures;
		}
	}
	return failures ? 1 : 0;
}
