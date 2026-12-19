// Copyright (C) 2026 Darling Developers
//
// The structurizer of AIR::Function::analyze() gives every conditional branch a merge block and every loop a merge
// and a continue block, from the dominator and post-dominator sets of the function's blocks. The dominator-sets test
// checks the solver of those sets alone; this one checks what analyze() makes of them: which blocks become the
// headers, merges and continue targets in the SPIR-V. Each kernel here is written by hand as LLVM IR with one control
// flow shape, and every block first adds a number of its own to a value, by which the SPIR-V block it became is
// recognized. The translator adds blocks of its own (a continue block after a latch, a block for a selection in a loop
// header, a merge block that is never reached); those are named by their position in the SPIR-V function.
// The last two functions have more than 64 blocks, so their block sets span several words.
//
// The expected structure is what the translator gave with the std::set block sets, before they became bitsets: the
// change must not alter it. For the two large functions it is kept as a hash.

#include "../../src/iridium/air.cpp"
#include <llvm-c/BitWriter.h>
#include <llvm-c/IRReader.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

// the number a block adds first: 1000 + its position in the function
constexpr uint32_t firstTag = 1000;

struct Block {
	std::string name;
	// "" for a block that returns, one label for a branch, two for a conditional branch
	std::vector<std::string> successors;
};

struct Case {
	const char* what;
	std::vector<Block> blocks;
	// "header:S>merge" for a selection and "header:L>merge,continue" for a loop, in the order of the SPIR-V blocks,
	// separated by spaces; a block the translator added is "#" and its position among the function's blocks
	std::string expected;
	// when `expected` is empty: the FNV-1a hash of that text
	uint64_t expectedHash = 0;
};

uint64_t hashOf(const std::string& text) {
	uint64_t hash = 0xcbf29ce484222325ull;
	for (unsigned char c: text) {
		hash = (hash ^ c) * 0x100000001b3ull;
	}
	return hash;
}

std::string irOf(const std::vector<Block>& blocks) {
	std::string ir = "define void @kernel_main(i32 %x) {\n";
	for (size_t i = 0; i < blocks.size(); ++i) {
		const auto& block = blocks[i];
		std::string n = std::to_string(i);
		ir += block.name + ":\n";
		ir += "  %tag" + n + " = add i32 %x, " + std::to_string(firstTag + i) + "\n";
		if (block.successors.empty()) {
			ir += "  ret void\n";
		} else if (block.successors.size() == 1) {
			ir += "  br label %" + block.successors[0] + "\n";
		} else {
			// a condition of its own for every branch: none follows from the others
			ir += "  %m" + n + " = mul i32 %x, " + std::to_string(2 * i + 3) + "\n  %cond" + n + " = icmp slt i32 %m" + n + ", 0\n";
			ir += "  br i1 %cond" + n + ", label %" + block.successors[0] + ", label %" + block.successors[1] + "\n";
		}
	}
	ir += R"(}
!air.kernel = !{!0}
!0 = !{ptr @kernel_main, !1, !2}
!1 = !{}
!2 = !{!3}
!3 = !{i32 0, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"x"}
)";
	return ir;
}

// the structure of the SPIR-V the kernel translates to, in the form of Case::expected, or the error
std::string structureOf(const std::vector<Block>& blocks) {
	auto ir = irOf(blocks);
	LLVMContextRef context = LLVMContextCreate();
	LLVMMemoryBufferRef source = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir.data(), ir.size(), "structured-control-flow");
	LLVMModuleRef module = nullptr;
	char* error = nullptr;
	if (LLVMParseIRInContext(context, source, &module, &error)) {
		return std::string("cannot parse the IR: ") + error;
	}
	LLVMMemoryBufferRef bitcode = LLVMWriteBitcodeToMemoryBuffer(module);
	LLVMDisposeModule(module);
	LLVMContextDispose(context);

	std::vector<uint32_t> words;
	try {
		Iridium::AIR::Function translated(Iridium::AIR::Function::Type::Kernel, "kernel_main", LLVMGetBufferStart(bitcode), LLVMGetBufferSize(bitcode));
		Iridium::SPIRV::Builder builder;
		builder.setVersion(1, 5);
		builder.requireCapability(Iridium::SPIRV::Capability::Shader);
		builder.requireCapability(Iridium::SPIRV::Capability::PhysicalStorageBufferAddresses);
		builder.setAddressingModel(Iridium::SPIRV::AddressingModel::PhysicalStorageBuffer64);
		builder.setMemoryModel(Iridium::SPIRV::MemoryModel::GLSL450);
		Iridium::OutputInfo info;
		translated.analyze(builder, info);
		size_t size = 0;
		auto bytes = static_cast<uint32_t*>(builder.finalize(size));
		words.assign(bytes, bytes + size / sizeof(uint32_t));
		std::free(bytes);
	} catch (const std::exception& e) {
		LLVMDisposeMemoryBuffer(bitcode);
		return std::string("translation failed: ") + e.what();
	}
	LLVMDisposeMemoryBuffer(bitcode);

	constexpr uint32_t opConstant = 43, opIAdd = 128, opLoopMerge = 246, opSelectionMerge = 247, opLabel = 248;
	// the tag constants, and then the name of each SPIR-V block from the first tag it adds
	std::map<uint32_t, uint32_t> tagOfConstant;
	std::map<uint32_t, std::string> nameOfLabel;
	std::map<uint32_t, size_t> positionOfLabel;
	uint32_t currentLabel = 0;
	for (size_t at = 5; at < words.size() && (words[at] >> 16) != 0; at += words[at] >> 16) {
		uint32_t opcode = words[at] & 0xffff, count = words[at] >> 16;
		if (opcode == opConstant && count == 4 && words[at + 3] >= firstTag && words[at + 3] < firstTag + blocks.size()) {
			tagOfConstant[words[at + 2]] = words[at + 3];
		} else if (opcode == opLabel) {
			currentLabel = words[at + 1];
			positionOfLabel.emplace(currentLabel, positionOfLabel.size());
		} else if (opcode == opIAdd && count == 5 && currentLabel && !nameOfLabel.count(currentLabel) && tagOfConstant.count(words[at + 4])) {
			nameOfLabel[currentLabel] = blocks[tagOfConstant[words[at + 4]] - firstTag].name;
		}
	}
	// A kernel starts with the check that leaves for a thread beyond the grid size: its own block and the block that
	// returns come first and are left out, so that the blocks of the case count from the entry block.
	constexpr size_t gridCheckBlocks = 2;
	// a block the translator added has no tag
	auto name = [&](uint32_t label) {
		auto found = nameOfLabel.find(label);
		return found == nameOfLabel.end() ? "#" + std::to_string(positionOfLabel.at(label) - gridCheckBlocks) : found->second;
	};
	std::vector<std::string> structure;
	currentLabel = 0;
	for (size_t at = 5; at < words.size() && (words[at] >> 16) != 0; at += words[at] >> 16) {
		uint32_t opcode = words[at] & 0xffff;
		if (opcode == opLabel) {
			currentLabel = words[at + 1];
		} else if (opcode == opSelectionMerge) {
			if (positionOfLabel.at(currentLabel) == 0) {
				continue;
			}
			structure.push_back(name(currentLabel) + ":S>" + name(words[at + 1]));
		} else if (opcode == opLoopMerge) {
			structure.push_back(name(currentLabel) + ":L>" + name(words[at + 1]) + "," + name(words[at + 2]));
		}
	}
	std::string result;
	for (const auto& entry: structure) {
		result += (result.empty() ? "" : " ") + entry;
	}
	return result;
}

// An outer loop around `count` if/else diamonds in a row; with `inner`, every fifth diamond is followed by a while loop.
Case chain(const char* what, size_t count, bool inner, uint64_t expectedHash) {
	Case result { what, {}, "", expectedHash };
	auto n = [](const char* prefix, size_t i) { return prefix + std::to_string(i); };
	result.blocks.push_back({ "entry", { "h" } });
	result.blocks.push_back({ "h", { "d0", "exit" } });
	for (size_t i = 0; i < count; ++i) {
		bool loop = inner && i % 5 == 4;
		std::string next = i + 1 < count ? n("d", i + 1) : "latch";
		result.blocks.push_back({ n("d", i), { n("t", i), n("e", i) } });
		result.blocks.push_back({ n("t", i), { n("j", i) } });
		result.blocks.push_back({ n("e", i), { n("j", i) } });
		result.blocks.push_back({ n("j", i), { loop ? n("w", i) : next } });
		if (loop) {
			result.blocks.push_back({ n("w", i), { n("b", i), next } });
			result.blocks.push_back({ n("b", i), { n("w", i) } });
		}
	}
	result.blocks.push_back({ "latch", { "h" } });
	result.blocks.push_back({ "exit", {} });
	return result;
}

}

int main(int argc, char** argv) {
	if (!Iridium::DynamicLLVM::init()) {
		return 2;
	}
	// with an argument, only say what each kernel translates to
	bool print = argc > 1;

	std::vector<Case> cases {
		{ "an if with an else", {
			{ "entry", { "a", "b" } }, { "a", { "m" } }, { "b", { "m" } }, { "m", {} },
		}, "entry:S>#2 #2:S>m" },
		{ "an if without an else", {
			{ "entry", { "a", "m" } }, { "a", { "m" } }, { "m", {} },
		}, "entry:S>m" },
		{ "an if in an if", {
			{ "entry", { "a", "m" } }, { "a", { "a1", "a2" } }, { "a1", { "am" } }, { "a2", { "am" } }, { "am", { "m" } }, { "m", {} },
		}, "entry:S>#6 a:S>#3 #3:S>am" },
		{ "a while loop", {
			{ "entry", { "h" } }, { "h", { "body", "exit" } }, { "body", { "h" } }, { "exit", {} },
		}, "h:L>exit,#5 #2:S>#4" },
		{ "a loop that is one block", {
			{ "entry", { "body" } }, { "body", { "body", "exit" } }, { "exit", {} },
		}, "body:L>exit,#2" },
		{ "an if in a loop", {
			{ "entry", { "h" } }, { "h", { "body", "exit" } }, { "body", { "t", "e" } }, { "t", { "j" } }, { "e", { "j" } }, { "j", { "h" } }, { "exit", {} },
		}, "h:L>exit,#9 #2:S>#8 body:S>#5 #5:S>j" },
		{ "a loop in a loop", {
			{ "entry", { "h1" } }, { "h1", { "h2", "exit" } }, { "h2", { "body2", "latch1" } }, { "body2", { "h2" } }, { "latch1", { "h1" } }, { "exit", {} },
		}, "h1:L>exit,#10 #2:S>#9 h2:L>latch1,#7 #4:S>#6" },
		{ "a loop whose header branches to two blocks of the loop", {
			{ "entry", { "h" } }, { "h", { "a", "b" } }, { "a", { "latch" } }, { "b", { "latch" } }, { "latch", { "h", "exit" } }, { "exit", {} },
		}, "h:L>exit,#7 #2:S>#4 #4:S>latch" },
		{ "an if after a loop", {
			{ "entry", { "h" } }, { "h", { "body", "after" } }, { "body", { "h" } }, { "after", { "a", "m" } }, { "a", { "m" } }, { "m", {} },
		}, "h:L>after,#5 #2:S>#4 after:S>m" },
		{ "a loop in an if in a loop, declared out of order", {
			{ "entry", { "h1" } }, { "exit", {} }, { "latch1", { "h1" } }, { "body2", { "h2" } }, { "h2", { "body2", "j" } },
			{ "j", { "latch1" } }, { "c", { "h2", "j" } }, { "h1", { "c", "exit" } },
		}, "h1:L>exit,#12 #2:S>#11 c:S>j h2:L>#9,#8 #5:S>#7" },
		{ "a loop that leaves from its latch, with a block between", {
			{ "entry", { "h" } }, { "h", { "a" } }, { "a", { "latch" } }, { "latch", { "h", "exit" } }, { "exit", {} },
		}, "h:L>exit,#2" },
		{ "a loop with a break", {
			{ "entry", { "h" } }, { "h", { "body", "exit" } }, { "body", { "exit", "latch" } }, { "latch", { "h" } }, { "exit", {} },
		}, "h:L>exit,#5 #2:S>#4" },
		{ "two ifs that end at one block", {
			{ "entry", { "a", "m" } }, { "a", { "b", "m" } }, { "b", { "m" } }, { "m", {} },
		}, "entry:S>m a:S>#3" },
		{ "a loop with a break around an if, in an if", {
			{ "entry", { "h", "m" } }, { "h", { "body", "m" } }, { "body", { "t", "e" } }, { "t", { "m" } }, { "e", { "latch" } },
			{ "latch", { "h" } }, { "m", {} },
		}, "entry:S>m h:L>#8,#7 #2:S>#6 body:S>#5 #8:S>#10" },
		{ "a loop that leaves from its latch, with an if in its body", {
			{ "entry", { "h" } }, { "h", { "a" } }, { "a", { "b", "latch" } }, { "b", { "latch" } }, { "latch", { "h", "exit" } }, { "exit", {} },
		}, "h:L>exit,#5 #2:S>latch" },
		{ "a while loop in an if", {
			{ "entry", { "h", "exit" } }, { "h", { "body", "exit" } }, { "body", { "h" } }, { "exit", {} },
		}, "entry:S>exit h:L>#6,#5 #2:S>#4" },
		chain("an outer loop around 20 ifs (84 blocks)", 20, false, 0xc04dfb04a452ee0aull),
		chain("an outer loop around 30 ifs and 6 loops (136 blocks)", 30, true, 0xda1b79dc43c3328dull),
	};

	unsigned failures = 0;
	for (const auto& test: cases) {
		auto got = structureOf(test.blocks);
		if (print) {
			std::printf("%s: %016llx %s\n", test.what, static_cast<unsigned long long>(hashOf(got)), got.c_str());
			continue;
		}
		bool ok = test.expected.empty() ? hashOf(got) == test.expectedHash : got == test.expected;
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", test.what);
		if (!ok) {
			std::printf("     expected %s\n     got      %s\n", test.expected.c_str(), got.c_str());
		}
		failures += !ok;
	}
	return failures ? 1 : 0;
}
