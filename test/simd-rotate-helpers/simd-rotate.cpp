// Copyright (C) 2026 Lubos Dolezel

#include "helper-edge.hpp"
#include "../air-authored-test.hpp"
#include "quad-arith.h"
#include "quad-votes.h"
#include "simd_shuffle_rotate_down.h"
#include "simd_shuffle_rotate_up.h"

#include <array>
#include <sstream>
#include <vector>

namespace {

template<typename T, size_t components>
void check(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& library,
	const char* kernel, size_t slots, unsigned delta) {
	using Value = std::array<T, components>;
	auto pipeline = gpu.device->newComputePipelineState(library->newFunction(kernel));
	auto width = pipeline->threadExecutionWidth();
	for (size_t active: { width, width + 3 }) {
		std::vector<Value> input(active);
		for (size_t lane = 0; lane < input.size(); ++lane) {
			for (size_t c = 0; c < components; ++c) input[lane][c] = static_cast<T>(lane + c * 17);
		}
		auto out = gpu.dispatch(library, kernel, input.data(), input.size() * sizeof(Value),
			input.size() * slots * sizeof(Value), active, width * 2);
		const auto* got = static_cast<const Value*>(out->contents());
		for (size_t lane = 0; lane < active; ++lane) {
			size_t base = lane / width * width;
			if (slots == 3) {
				for (size_t component = 0; component < components; ++component) {
					double expected = 0;
					for (size_t source = base; source < std::min(active, base + width); ++source) {
						expected += input[source][component];
					}
					if (got[lane * slots][component] != static_cast<T>(static_cast<int64_t>(expected))) {
						throw std::runtime_error("SIMD narrow sum readback differs");
					}
				}
			}
			for (unsigned direction: { 0u, 1u }) {
				size_t offset = direction == 0 ? width - delta % width : delta;
				size_t source = base + (lane - base + offset) % width;
				if (source >= active) source = lane;
				if (got[lane * slots + slots - 2 + direction] != input[source]) {
					std::fprintf(stderr, "%s: lane %zu, active %zu, delta %u, direction %u\n", kernel, lane, active, delta, direction);
					throw std::runtime_error("SIMD rotate readback differs");
				}
			}
		}
	}
	std::printf("PASS %s rotate by %u on full and partial subgroups (%zu-bit, %zu components)\n", kernel, delta, sizeof(T) * 8, components);
}

std::shared_ptr<Indium::Library> rotateLibrary(AirTest::Device& gpu, const std::string& metalType,
	const std::string& scalar, const std::string& suffix, size_t components, size_t scalarBytes, unsigned delta) {
	const auto type = components == 1 ? scalar : "<4 x " + scalar + ">";
	const auto size = components * scalarBytes;
	std::ostringstream air;
	air << "target datalayout = \"e-p:64:64-p1:64:64-i64:64\"\n";
	for (const auto* direction: { "up", "down" }) {
		air << "declare " << type << " @air.simd_shuffle_rotate_" << direction << suffix << "(" << type << ", i16)\n";
	}
	air << "declare " << type << " @air.simd_sum" << suffix << "(" << type << ")\n";
	air << "define void @rotate_values(ptr addrspace(1) %o, ptr addrspace(1) %a, i32 %i) {\n"
		<< "  %input = getelementptr " << type << ", ptr addrspace(1) %a, i32 %i\n"
		<< "  %value = load " << type << ", ptr addrspace(1) %input, align " << size << "\n"
		<< "  %sum = call " << type << " @air.simd_sum" << suffix << "(" << type << " %value)\n"
		<< "  %start = mul i32 %i, 3\n"
		<< "  %total = getelementptr " << type << ", ptr addrspace(1) %o, i32 %start\n"
		<< "  store " << type << " %sum, ptr addrspace(1) %total, align " << size << "\n"
		<< "  %base = add i32 %start, 1\n"
		<< "  %next = add i32 %start, 2\n";
	for (const auto* direction: { "up", "down" }) {
		const std::string lane(direction);
		air << "  %" << lane << " = call " << type << " @air.simd_shuffle_rotate_" << lane << suffix
			<< "(" << type << " %value, i16 " << delta << ")\n"
			<< "  %o_" << lane << " = getelementptr " << type << ", ptr addrspace(1) %o, i32 " << (lane == "up" ? "%base" : "%next") << "\n"
			<< "  store " << type << " %" << lane << ", ptr addrspace(1) %o_" << lane << ", align " << size << "\n";
	}
	air << "  ret void\n}\n"
		<< "!air.kernel = !{!0}\n!0 = !{ptr @rotate_values, !1, !2}\n!1 = !{}\n!2 = !{!3, !4, !5}\n";
	for (size_t i = 0; i < 2; ++i) {
		air << "!" << 3 + i << " = !{i32 " << i << ", !\"air.buffer\", !\"air.location_index\", i32 " << i
			<< ", i32 1, !\"air.read" << (i == 0 ? "_write" : "") << "\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 " << size
			<< ", !\"air.arg_type_align_size\", i32 " << size << ", !\"air.arg_type_name\", !\"" << metalType << (components == 4 ? "4" : "") << "\"}\n";
	}
	air << "!5 = !{i32 2, !\"air.thread_position_in_grid\", !\"air.arg_type_name\", !\"uint\"}\n";
	return AirTest::authoredLibrary(gpu.device, air.str(), Iridium::AIR::Function::Type::Kernel, { "rotate_values" });
}

template<typename T>
void checkDeltas(AirTest::Device& gpu, const char* metal, const char* llvm, const char* sign, const char* token) {
	for (unsigned delta: { 0u, 1u, 11u }) {
		auto scalar = rotateLibrary(gpu, metal, llvm, std::string(sign) + token, 1, sizeof(T), delta);
		check<T, 1>(gpu, scalar, "rotate_values", 3, delta);
		auto vector = rotateLibrary(gpu, metal, llvm, std::string(sign) + "v4" + token, 4, sizeof(T), delta);
		check<T, 4>(gpu, vector, "rotate_values", 3, delta);
	}
}

void checkUnitRotate(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& library, const char* kernel, bool down) {
	auto width = gpu.device->newComputePipelineState(library->newFunction(kernel))->threadExecutionWidth();
	using Value = std::array<float, 4>;
	std::vector<Value> input(width);
	for (size_t i = 0; i < width; ++i) input[i][0] = i + 1;
	auto result = gpu.dispatch(library, kernel, input.data(), input.size() * sizeof(Value),
		input.size() * sizeof(Value), width, width);
	auto* got = static_cast<const Value*>(result->contents());
	for (size_t i = 0; i < width; ++i) {
		float expected = input[(i + (down ? 1 : width - 1)) % width][0];
		if (got[i] != Value { expected, expected, expected, expected }) {
			throw std::runtime_error("unit SIMD rotate readback differs");
		}
	}
	std::printf("PASS %s\n", kernel);
}

void checkHelpers(AirTest::Device& gpu) {
	auto library = gpu.library(quad_votes_metallib, quad_votes_metallib_len);
	auto pixels = checkHelperEdge(gpu, library);

	std::ostringstream air;
	air << "declare i1 @air.quad_is_helper_thread()\n"
		<< "declare i32 @air.quad_shuffle.u.i32(i32, i16)\n"
		<< "define <4 x float> @helper_shuffle() {\n"
		<< "  %helper = call i1 @air.quad_is_helper_thread()\n"
		<< "  %flag = zext i1 %helper to i32\n";
	for (unsigned lane = 0; lane < 4; ++lane) {
		air << "  %lane" << lane << " = call i32 @air.quad_shuffle.u.i32(i32 %flag, i16 " << lane << ")\n";
	}
	air << "  %selector = zext i1 %helper to i16\n"
		<< "  %dynamic = call i32 @air.quad_shuffle.u.i32(i32 %flag, i16 %selector)\n"
		<< "  %first = or i32 %lane0, %lane1\n"
		<< "  %second = or i32 %lane2, %lane3\n"
		<< "  %neighbor = or i32 %first, %second\n"
		<< "  %value = uitofp i32 %neighbor to float\n"
		<< "  %color = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %value, i32 0\n"
		<< "  %selected = uitofp i32 %dynamic to float\n"
		<< "  %expected = uitofp i32 %lane0 to float\n"
		<< "  %result = insertelement <4 x float> %color, float %selected, i32 1\n"
		<< "  %compare = insertelement <4 x float> %result, float %expected, i32 2\n"
		<< "  ret <4 x float> %compare\n}\n"
		<< "!air.fragment = !{!0}\n!0 = !{ptr @helper_shuffle, !1, !2}\n!1 = !{!3}\n!2 = !{}\n"
		<< "!3 = !{!\"air.render_target\", i32 0, i32 0, !\"air.arg_type_name\", !\"float4\"}\n";
	auto shuffled = AirTest::authoredLibrary(gpu.device, air.str(), Iridium::AIR::Function::Type::Fragment, { "helper_shuffle" });
	auto shufflePixels = AirTest::draw(gpu, library->newFunction("vs"), shuffled->newFunction("helper_shuffle"),
		8, 8, 1, Indium::PrimitiveType::Triangle, 3, [](auto&) {});
	for (size_t i = 0; i < pixels.size(); ++i) {
		float expected = pixels[i][3] == -1 ? -1 : pixels[i][0] > 0;
		if (shufflePixels[i][0] != expected) throw std::runtime_error("quad shuffle did not read the helper flag");
		if (shufflePixels[i][1] != shufflePixels[i][2]) throw std::runtime_error("divergent quad shuffle readback differs");
	}
	std::puts("PASS quad shuffles see helper neighbors");

}

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		auto library = gpu.library(quad_arith_metallib, quad_arith_metallib_len);
		check<int8_t, 1>(gpu, library, "q_char", 17, 3);
		check<int8_t, 4>(gpu, library, "q_char4", 17, 3);
		check<int16_t, 1>(gpu, library, "q_short", 17, 3);
		check<int16_t, 4>(gpu, library, "q_short4", 17, 3);
		check<int32_t, 1>(gpu, library, "q_int", 17, 3);
		check<int32_t, 4>(gpu, library, "q_int4", 17, 3);
		check<uint32_t, 1>(gpu, library, "q_uint", 17, 3);
		check<uint32_t, 4>(gpu, library, "q_uint4", 17, 3);
		check<float, 1>(gpu, library, "q_float", 14, 3);
		check<float, 4>(gpu, library, "q_float4", 14, 3);
		check<_Float16, 1>(gpu, library, "q_half", 14, 3);
		check<_Float16, 4>(gpu, library, "q_half4", 14, 3);
		auto up = gpu.library(simd_shuffle_rotate_up_metallib, simd_shuffle_rotate_up_metallib_len);
		auto down = gpu.library(simd_shuffle_rotate_down_metallib, simd_shuffle_rotate_down_metallib_len);
		checkUnitRotate(gpu, up, "k_simd_shuffle_rotate_up", false);
		checkUnitRotate(gpu, down, "k_simd_shuffle_rotate_down", true);
		checkDeltas<int8_t>(gpu, "char", "i8", ".s.", "i8");
		checkDeltas<int16_t>(gpu, "short", "i16", ".s.", "i16");
		checkDeltas<int32_t>(gpu, "int", "i32", ".s.", "i32");
		checkDeltas<uint32_t>(gpu, "uint", "i32", ".u.", "i32");
		checkDeltas<float>(gpu, "float", "float", ".", "f32");
		checkDeltas<_Float16>(gpu, "half", "half", ".", "f16");
		checkHelpers(gpu);
	});
}
