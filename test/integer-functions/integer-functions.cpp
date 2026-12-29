// Copyright (C) 2026 Lubos Dolezel

#include "../air-function-test.hpp"
#include "../air-authored-test.hpp"

#include <sstream>
#include "integer.h"

#include <algorithm>
#include <array>
#include <limits>
#include <type_traits>
#include <vector>

namespace {

template<typename T, size_t width>
void check(AirTest::Device& gpu, const std::shared_ptr<Indium::Library>& library, const char* kernel) {
	using Wide = __int128;
	using Product = std::conditional_t<std::is_signed_v<T>, __int128, unsigned __int128>;
	constexpr Wide minimum = std::numeric_limits<T>::min();
	constexpr Wide maximum = std::numeric_limits<T>::max();
	constexpr bool signedType = std::is_signed_v<T>;
	constexpr size_t bits = sizeof(T) * 8;
	constexpr size_t slots = bits == 32 ? 9 : 7;
	constexpr size_t values = 7;
	constexpr size_t combinations = values * values * values;
	const std::array<Wide, values> extreme { minimum, maximum, signedType ? -1 : maximum, 0, 1, 23, signedType ? -97 : 97 };
	const std::array<Wide, values> narrow { signedType ? -(1 << 23) : 0, signedType ? (1 << 23) - 1 : (1 << 24) - 1,
		signedType ? -1 : (1 << 24) - 1, 0, 1, 199, signedType ? -331 : 331 };

	std::vector<T> input((combinations * 2) * 3 * width);
	std::vector<T> expected((combinations * 2) * slots * width);
	for (size_t t = 0; t < combinations * 2; ++t) {
		for (size_t c = 0; c < width; ++c) {
			auto permutation = (t + 59 * c) % combinations;
			const auto& set = t < combinations ? extreme : narrow;
			Wide x = set[permutation % values];
			Wide y = set[(permutation / values) % values];
			Wide z = extreme[permutation / (values * values)];
			if (bits != 32 && t >= combinations) continue;
			input[(t * 3) * width + c] = static_cast<T>(x);
			input[(t * 3 + 1) * width + c] = static_cast<T>(y);
			input[(t * 3 + 2) * width + c] = static_cast<T>(z);
			// The intermediate product and add retain all bits for both signednesses.
			Product product = Product(x) * Product(y);
			Wide high = product >> bits;
			auto saturated = [&](const __int128 value) {
				return static_cast<T>(std::clamp(value, __int128(minimum), __int128(maximum)));
			};
			auto multiplyAdd = [&](Product value) -> T {
				if constexpr (!signedType) return static_cast<T>(std::min(value + Product(z), Product(maximum)));
				return saturated(value + z);
			};
			const std::array<T, 9> result {
				static_cast<T>((x + y) >> 1), static_cast<T>((x + y + 1) >> 1),
				static_cast<T>(high + z), multiplyAdd(product), static_cast<T>(high),
				saturated(x + y), saturated(x - y), static_cast<T>(product + z), static_cast<T>(product),
			};
			for (size_t slot = 0; slot < slots; ++slot) expected[(t * slots + slot) * width + c] = result[slot];
		}
	}
	size_t rows = bits == 32 ? combinations * 2 : combinations;
	auto out = gpu.dispatch(library, kernel, input.data(), rows * 3 * width * sizeof(T), rows * slots * width * sizeof(T), rows, 32);
	const auto* got = static_cast<const T*>(out->contents());
	for (size_t t = 0; t < rows; ++t) {
		for (size_t slot = 0; slot < slots; ++slot) {
			if (slot >= 7 && t < combinations) continue; // Only the second set keeps both operands within 24 bits.
			for (size_t c = 0; c < width; ++c) {
				auto index = (t * slots + slot) * width + c;
				if (got[index] != expected[index]) {
					std::fprintf(stderr, "%s case %zu component %zu operation %zu: got %lld, expected %lld\n",
						kernel, t, c, slot, static_cast<long long>(got[index]), static_cast<long long>(expected[index]));
					throw std::runtime_error("integer readback differs");
				}
			}
		}
	}
	std::printf("PASS %s (%zu inputs)\n", kernel, rows * width);
}

// The supplied integer metallib stops at int and uint. Exercise 64-bit lowering using
// the intrinsic signatures of the narrower fixture with the 64-bit operand types.
std::shared_ptr<Indium::Library> wideLibrary(AirTest::Device& gpu, const std::string& name, bool signedType, size_t width) {
	std::string type = width == 1 ? "i64" : "<4 x i64>";
	std::string token = width == 1 ? "i64" : "v4i64";
	std::string metalType = signedType ? "long" : "ulong";
	if (width != 1) metalType += "4";
	std::ostringstream air;
	air << "target datalayout = \"e-p:64:64-p1:64:64-i64:64-v256:256\"\n";
	const std::array<const char*, 7> operations { "hadd", "rhadd", "mad_hi", "mad_sat", "mul_hi", "add_sat", "sub_sat" };
	auto intrinsic = [&](size_t i) { return std::string("air.") + operations[i] + (signedType ? ".s." : ".u.") + token; };
	for (size_t i = 0; i < operations.size(); ++i) {
		air << "declare " << type << " @" << intrinsic(i) << "(" << type << ", " << type;
		if (i == 2 || i == 3) air << ", " << type;
		air << ")\n";
	}
	air << "define void @" << name << "(ptr addrspace(1) %out, ptr addrspace(1) %in, i32 %id) {\n"
		<< "  %input = mul i32 %id, 3\n"
		<< "  %output = mul i32 %id, 7\n";
	for (size_t i = 0; i < 3; ++i) {
		air << "  %ii" << i << " = add i32 %input, " << i << "\n"
			<< "  %ip" << i << " = getelementptr " << type << ", ptr addrspace(1) %in, i32 %ii" << i << "\n"
			<< "  %v" << i << " = load " << type << ", ptr addrspace(1) %ip" << i << ", align " << 8 * width << "\n";
	}
	for (size_t i = 0; i < operations.size(); ++i) {
		air << "  %r" << i << " = call " << type << " @" << intrinsic(i) << "(" << type << " %v0, " << type << " %v1";
		if (i == 2 || i == 3) air << ", " << type << " %v2";
		air << ")\n  %oi" << i << " = add i32 %output, " << i
			<< "\n  %op" << i << " = getelementptr " << type << ", ptr addrspace(1) %out, i32 %oi" << i
			<< "\n  store " << type << " %r" << i << ", ptr addrspace(1) %op" << i << ", align " << 8 * width << "\n";
	}
	air << "  ret void\n}\n"
		<< "!air.kernel = !{!0}\n!0 = !{ptr @" << name << ", !1, !2}\n!1 = !{}\n!2 = !{!3, !4, !5}\n";
	for (size_t i = 0; i < 2; ++i) {
		air << "!" << 3 + i << " = !{i32 " << i << ", !\"air.buffer\", !\"air.location_index\", i32 " << i
			<< ", i32 1, !\"air.read" << (i == 0 ? "_write" : "") << "\", !\"air.address_space\", i32 1"
			<< ", !\"air.arg_type_size\", i32 " << 8 * width << ", !\"air.arg_type_align_size\", i32 " << 8 * width
			<< ", !\"air.arg_type_name\", !\"" << metalType << "\"}\n";
	}
	air << "!5 = !{i32 2, !\"air.thread_position_in_grid\", !\"air.arg_type_name\", !\"uint\"}\n";
	return AirTest::authoredLibrary(gpu.device, air.str(), Iridium::AIR::Function::Type::Kernel, { name });
}

}

int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		auto library = gpu.library(integer_metallib, integer_metallib_len);
		check<int8_t, 1>(gpu, library, "i_char");
		check<int8_t, 4>(gpu, library, "i_char4");
		check<uint8_t, 1>(gpu, library, "i_uchar");
		check<uint8_t, 4>(gpu, library, "i_uchar4");
		check<int16_t, 1>(gpu, library, "i_short");
		check<int16_t, 4>(gpu, library, "i_short4");
		check<uint16_t, 1>(gpu, library, "i_ushort");
		check<uint16_t, 4>(gpu, library, "i_ushort4");
		check<int32_t, 1>(gpu, library, "i_int");
		check<int32_t, 4>(gpu, library, "i_int4");
		check<uint32_t, 1>(gpu, library, "i_uint");
		check<uint32_t, 4>(gpu, library, "i_uint4");
		check<int64_t, 1>(gpu, wideLibrary(gpu, "i_long", true, 1), "i_long");
		check<int64_t, 4>(gpu, wideLibrary(gpu, "i_long4", true, 4), "i_long4");
		check<uint64_t, 1>(gpu, wideLibrary(gpu, "i_ulong", false, 1), "i_ulong");
		check<uint64_t, 4>(gpu, wideLibrary(gpu, "i_ulong4", false, 4), "i_ulong4");
	});
}
