// Dual-source fragment outputs (Location L, Index 1) must not be treated as attachment writes by
// clampFragmentOutputs (neither extended-range OutputClamp nor A8Unorm alphaToRed), and the R8
// fallback for A8Unorm must map Source1Color / OneMinusSource1Color to Source1Alpha /
// OneMinusSource1Alpha so Index 1 keeps its alpha intact in .a.

#include <indium/library.private.hpp>
#include <indium/render-pipeline.private.hpp>

#include <cstdio>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

unsigned failures = 0;

void report(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	std::fflush(stdout);
	failures += !ok;
}

using Words = std::vector<uint32_t>;

constexpr uint32_t idOut0 = 10;
constexpr uint32_t idOut1 = 11;

uint32_t op(uint32_t opcode, uint32_t count) {
	return (count << 16) | opcode;
}

void append(Words& words, std::initializer_list<uint32_t> more) {
	words.insert(words.end(), more.begin(), more.end());
}

// Builds a minimal SPIR-V 1.5 fragment module with two Location 0 outputs:
// id 10 (`out0`, undecorated or `Index 0`) and id 11 (`out1`, `Index 1`).
Words buildDualSourceModule(bool explicitZeroIndex, bool out0Vec4, bool out1Vec4) {
	constexpr uint32_t magic = 0x07230203;
	constexpr uint32_t version15 = 0x00010500;
	constexpr uint32_t idVoid = 1, idFn = 2, idF32 = 3, idVec4 = 4, idPtrVec4 = 5, idMain = 6,
		idPtrF32 = 7, idZero = 8, idZero4 = 9, idLabel = 12, bound = 13;

	Words words { magic, version15, 0, bound, 0 };
	append(words, { op(17, 2), 1 }); // OpCapability Shader
	append(words, { op(14, 3), 0, 1 }); // OpMemoryModel Logical GLSL450
	append(words, { op(15, 7), 4, idMain, 0x6e69616d, 0, idOut0, idOut1 }); // OpEntryPoint Fragment %main "main" %out0 %out1
	append(words, { op(16, 3), idMain, 7 }); // OpExecutionMode %main OriginUpperLeft
	append(words, { op(71, 4), idOut0, 30, 0 }); // OpDecorate %out0 Location 0
	if (explicitZeroIndex) {
		append(words, { op(71, 4), idOut0, 32, 0 }); // OpDecorate %out0 Index 0
	}
	append(words, { op(71, 4), idOut1, 30, 0 }); // OpDecorate %out1 Location 0
	append(words, { op(71, 4), idOut1, 32, 1 }); // OpDecorate %out1 Index 1

	append(words, { op(19, 2), idVoid }); // OpTypeVoid
	append(words, { op(33, 3), idFn, idVoid }); // OpTypeFunction %void
	append(words, { op(22, 3), idF32, 32 }); // OpTypeFloat 32
	append(words, { op(23, 4), idVec4, idF32, 4 }); // OpTypeVector %f32 4
	append(words, { op(32, 4), idPtrVec4, 3, idVec4 }); // OpTypePointer Output %vec4
	append(words, { op(32, 4), idPtrF32, 3, idF32 }); // OpTypePointer Output %f32
	append(words, { op(43, 4), idF32, idZero, 0 }); // OpConstant %f32 0.0
	append(words, { op(44, 7), idVec4, idZero4, idZero, idZero, idZero, idZero }); // OpConstantComposite %vec4
	append(words, { op(59, 4), out0Vec4 ? idPtrVec4 : idPtrF32, idOut0, 3 }); // OpVariable Output
	append(words, { op(59, 4), out1Vec4 ? idPtrVec4 : idPtrF32, idOut1, 3 }); // OpVariable Output

	append(words, { op(54, 5), idVoid, idMain, 0, idFn }); // OpFunction
	append(words, { op(248, 2), idLabel }); // OpLabel
	append(words, { op(62, 3), idOut0, out0Vec4 ? idZero4 : idZero }); // OpStore %out0
	append(words, { op(62, 3), idOut1, out1Vec4 ? idZero4 : idZero }); // OpStore %out1
	append(words, { op(253, 1) }); // OpReturn
	append(words, { op(56, 1) }); // OpFunctionEnd
	return words;
}

bool validateSpirv(const char* spirvValPath, const Words& words) {
	int input[2];
	if (pipe(input) != 0) {
		return false;
	}
	pid_t pid = fork();
	if (pid == 0) {
		dup2(input[0], 0);
		close(input[0]);
		close(input[1]);
		execlp(spirvValPath, spirvValPath, "--target-env", "vulkan1.3", "-", nullptr);
		_exit(127);
	}
	close(input[0]);
	const auto* bytes = reinterpret_cast<const uint8_t*>(words.data());
	const size_t size = words.size() * sizeof(uint32_t);
	bool written = pid > 0;
	for (size_t done = 0; written && done < size;) {
		ssize_t wrote = write(input[1], bytes + done, size - done);
		if (wrote <= 0) {
			written = false;
			break;
		}
		done += static_cast<size_t>(wrote);
	}
	close(input[1]);
	int status = 0;
	if (pid <= 0 || waitpid(pid, &status, 0) != pid) {
		return false;
	}
	return written && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

struct WrapperSummary {
	bool foundEntry = false;
	bool wrapped = false;
	std::set<uint32_t> loadedVars;
	std::set<uint32_t> storedVars;
	uint32_t fclampCount = 0;
	uint32_t shuffleCount = 0;
};

WrapperSummary inspectEntryWrapper(const Words& words) {
	constexpr uint32_t opEntryPoint = 15, opExtInst = 12, opFunction = 54, opFunctionEnd = 56,
		opLoad = 61, opStore = 62, opVectorShuffle = 79, glslFClamp = 43;

	WrapperSummary summary;
	uint32_t entryFunc = 0;
	for (size_t at = 5; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > words.size()) {
			return summary;
		}
		if (opcode == opEntryPoint && count >= 4) {
			entryFunc = words[at + 2];
			summary.foundEntry = true;
			break;
		}
		at += count;
	}
	summary.wrapped = summary.foundEntry && entryFunc != 6;

	bool inEntry = false;
	for (size_t at = 5; at < words.size();) {
		uint32_t count = words[at] >> 16;
		uint32_t opcode = words[at] & 0xffff;
		if (count == 0 || at + count > words.size()) {
			break;
		}
		if (opcode == opFunction && count >= 5) {
			inEntry = (words[at + 2] == entryFunc);
		} else if (opcode == opFunctionEnd) {
			inEntry = false;
		} else if (inEntry) {
			if (opcode == opLoad && count >= 4) {
				summary.loadedVars.insert(words[at + 3]);
			} else if (opcode == opStore && count >= 3) {
				summary.storedVars.insert(words[at + 1]);
			} else if (opcode == opExtInst && count >= 5 && words[at + 4] == glslFClamp) {
				++summary.fclampCount;
			} else if (opcode == opVectorShuffle) {
				++summary.shuffleCount;
			}
		}
		at += count;
	}
	return summary;
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 2 || !argv[1][0]) {
		std::fprintf(stderr, "usage: %s <spirv-val>\n", argv[0]);
		return 2;
	}
	const char* spirvVal = argv[1];

	const std::vector<Indium::OutputClamp> rangeClamp {
		{ 0, { -0.5f, -0.5f, -0.5f, 0.0f }, { 1.25f, 1.25f, 1.25f, 1.0f }, false }
	};
	const std::vector<Indium::OutputClamp> alphaToRedClamp {
		{ 0, {}, {}, true }
	};

	// 1. Extended-range OutputClamp with undecorated Index 0 and Index 1 (both vec4<f32>)
	{
		Words words = buildDualSourceModule(false, true, true);
		report(validateSpirv(spirvVal, words), "baseline undecorated dual-source module passes spirv-val");
		bool ok = Indium::clampFragmentOutputs(words, "main", rangeClamp);
		auto summary = inspectEntryWrapper(words);
		report(ok && validateSpirv(spirvVal, words), "extended-range clamp with undecorated Index 0 + Index 1 passes spirv-val");
		report(summary.wrapped && summary.fclampCount == 1
			&& summary.loadedVars.count(idOut0) == 1 && summary.storedVars.count(idOut0) == 1
			&& summary.loadedVars.count(idOut1) == 0 && summary.storedVars.count(idOut1) == 0,
			"extended-range clamp wraps Index 0 only and leaves Index 1 untouched");
	}

	// 2. Extended-range OutputClamp with explicit Index 0 and Index 1 (both vec4<f32>)
	{
		Words words = buildDualSourceModule(true, true, true);
		report(validateSpirv(spirvVal, words), "baseline explicit Index 0 module passes spirv-val");
		bool ok = Indium::clampFragmentOutputs(words, "main", rangeClamp);
		auto summary = inspectEntryWrapper(words);
		report(ok && validateSpirv(spirvVal, words), "extended-range clamp with explicit Index 0 + Index 1 passes spirv-val");
		report(summary.wrapped && summary.fclampCount == 1
			&& summary.loadedVars.count(idOut0) == 1 && summary.storedVars.count(idOut0) == 1
			&& summary.loadedVars.count(idOut1) == 0 && summary.storedVars.count(idOut1) == 0,
			"extended-range clamp wraps explicit Index 0 only and leaves Index 1 untouched");
	}

	// 3. A8Unorm alphaToRed with vec4<f32> Index 0 and vec4<f32> Index 1
	{
		Words words = buildDualSourceModule(false, true, true);
		bool ok = Indium::clampFragmentOutputs(words, "main", alphaToRedClamp);
		auto summary = inspectEntryWrapper(words);
		report(ok && validateSpirv(spirvVal, words), "alphaToRed with vec4 Index 0 + vec4 Index 1 passes spirv-val");
		report(summary.wrapped && summary.shuffleCount == 1
			&& summary.loadedVars.count(idOut0) == 1 && summary.storedVars.count(idOut0) == 1
			&& summary.loadedVars.count(idOut1) == 0 && summary.storedVars.count(idOut1) == 0,
			"alphaToRed shuffles Index 0 only and leaves Index 1 untouched");
	}

	// 4. A8Unorm alphaToRed with vec4<f32> Index 0 and scalar f32 Index 1 must not throw
	{
		Words words = buildDualSourceModule(false, true, false);
		bool threw = false;
		bool ok = false;
		try {
			ok = Indium::clampFragmentOutputs(words, "main", alphaToRedClamp);
		} catch (const std::runtime_error&) {
			threw = true;
		}
		auto summary = inspectEntryWrapper(words);
		report(!threw && ok && validateSpirv(spirvVal, words)
			&& summary.wrapped && summary.shuffleCount == 1
			&& summary.loadedVars.count(idOut0) == 1 && summary.storedVars.count(idOut0) == 1
			&& summary.loadedVars.count(idOut1) == 0 && summary.storedVars.count(idOut1) == 0,
			"alphaToRed succeeds when Index 0 is vec4<f32> and Index 1 is scalar float");
	}

	// 5. Negative control: alphaToRed still throws when primary Index 0 output is not vec4<f32>
	{
		Words words = buildDualSourceModule(false, false, true);
		bool threw = false;
		try {
			Indium::clampFragmentOutputs(words, "main", alphaToRedClamp);
		} catch (const std::runtime_error&) {
			threw = true;
		}
		report(threw, "alphaToRed still rejects non-vec4 primary Index 0 output");
	}

	// 6. R8 fallback blend factor mapping for dual-source alpha equation
	{
		using Indium::a8UnormAlphaFactorAsRed;
		report(a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_SRC1_COLOR) == VK_BLEND_FACTOR_SRC1_ALPHA
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR) == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_SRC1_ALPHA) == VK_BLEND_FACTOR_SRC1_ALPHA
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA) == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
			"A8Unorm R8 fallback maps Source1Color/OneMinusSource1Color to Source1Alpha/OneMinusSource1Alpha");
		report(a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_DST_ALPHA) == VK_BLEND_FACTOR_DST_COLOR
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA) == VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_SRC_ALPHA_SATURATE) == VK_BLEND_FACTOR_ONE
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_CONSTANT_COLOR) == VK_BLEND_FACTOR_CONSTANT_ALPHA
			&& a8UnormAlphaFactorAsRed(VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR) == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
			"A8Unorm R8 fallback preserves existing alpha factor mappings");
	}

	return failures ? 1 : 0;
}
