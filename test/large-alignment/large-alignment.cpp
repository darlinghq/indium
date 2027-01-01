// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// A load and a store through addresses that are aligned to 256 bytes, as the members of an alignas(256) structure are.
// The alignment has to reach the SPIR-V memory access, which Vulkan requires to have one: spirv-val checks the module
// that the program writes to its argument.

#include "../air-function-test.hpp"
#include "../air-authored-test.hpp"

namespace {

const char* source = R"(
define void @copy(ptr addrspace(1) %out, ptr addrspace(1) %in) {
  %v = load i32, ptr addrspace(1) %in, align 256
  store i32 %v, ptr addrspace(1) %out, align 256
  ret void
}
!air.kernel = !{!0}
!0 = !{ptr @copy, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
)";

}

// Copies one number with the kernel and compares; Example (#bybylang): fn main() { out = gpu.run("copy", value); check out == value }
int main(int argc, char** argv) {
	return AirTest::run([&](AirTest::Device& gpu) {
		auto library = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, { "copy" }, argc > 1 ? argv[1] : nullptr);
		const uint32_t value = 0x12345678;
		auto out = gpu.dispatch(library, "copy", &value, sizeof(value), sizeof(value), 1, 1);
		if (std::memcmp(out->contents(), &value, sizeof(value)) != 0) {
			throw std::runtime_error("the copy differs");
		}
		std::puts("PASS copy");
	});
}
