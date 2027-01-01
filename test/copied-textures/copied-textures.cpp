// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// A kernel that copies a texture as a 64-bit integer, as a structure of textures is copied, and reads through the copy.

#include "../air-function-test.hpp"
#include "../air-authored-test.hpp"

#include <array>

namespace {

const char* source = R"(
declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)

; a structure with a texture that is copied as 64-bit integers
define void @copied_texture(ptr addrspace(1) %a, ptr addrspace(1) %out) {
  %first = alloca { ptr addrspace(1) }, align 8
  %second = alloca { ptr addrspace(1) }, align 8
  store ptr addrspace(1) %a, ptr %first, align 8
  %bits = load i64, ptr %first, align 8
  store i64 %bits, ptr %second, align 8
  %t = load ptr addrspace(1), ptr %second, align 8
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @copied_texture, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"a"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
)";

}

// reads through the integer copy of a texture; Example (#bybylang): fn main() { out = run("copied_texture", texture); check out == texel }
int main(int argc, char** argv) {
	return AirTest::run([&](AirTest::Device& gpu) {
		const std::array<float, 4> texel { 1, 2, 3, 4 };
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, 1, 1, false);
		descriptor.usage = Indium::TextureUsage::ShaderRead;
		auto texture = gpu.device->newTexture(descriptor);
		texture->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, texel.data(), sizeof(texel));

		auto library = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, { "copied_texture" }, argc > 1 ? argv[1] : nullptr);
		auto out = gpu.device->newBuffer(sizeof(texel), Indium::ResourceOptions::StorageModeShared);
		std::memset(out->contents(), 0xa5, sizeof(texel));
		auto command = gpu.queue->commandBuffer();
		auto encoder = command->computeCommandEncoder();
		encoder->setComputePipelineState(gpu.device->newComputePipelineState(library->newFunction("copied_texture")));
		encoder->setTexture(texture, 0);
		encoder->setBuffer(out, 0, 0);
		encoder->dispatchThreadgroups({ 1, 1, 1 }, { 1, 1, 1 });
		encoder->endEncoding();
		gpu.complete(command);
		if (std::memcmp(out->contents(), texel.data(), sizeof(texel)) != 0) {
			throw std::runtime_error("the copy is not the texture that was copied");
		}
		std::printf("PASS a texture copied as an integer\n");
	});
}
