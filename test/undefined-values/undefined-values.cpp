// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// Kernels with texture and address variables that nothing was stored in. What an undefined texture or address gives is
// undefined, so the test only checks that such a kernel is translated, runs and still does everything else.

#include "../air-function-test.hpp"
#include "../air-authored-test.hpp"

#include <array>

namespace {

const char* source = R"(
declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)
declare i32 @air.get_width_texture_2d(ptr addrspace(1), i32)
declare i1 @air.is_null_texture_2d(ptr addrspace(1))

; a texture variable that is never set is asked, read and written; out = a's texel where the choice says so
define void @undefined_texture(ptr addrspace(1) %a, ptr addrspace(2) %choice, ptr addrspace(1) %out) {
  %variable = alloca ptr addrspace(1), align 8
  %t = load ptr addrspace(1), ptr %variable, align 8
  %null = call i1 @air.is_null_texture_2d(ptr addrspace(1) %t)
  %width = call i32 @air.get_width_texture_2d(ptr addrspace(1) %t, i32 0)
  %undefined = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, <4 x float> %undefined, i32 0, i32 2)
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %a, <2 x i32> zeroinitializer, i32 0)
  %c = load i32, ptr addrspace(2) %choice, align 4
  %use = icmp ne i32 %c, 0
  %w = uitofp i32 %width to float
  %n = select i1 %null, float 0.0, float %w
  %asked = insertelement <4 x float> %undefined, float %n, i32 0
  %result = select i1 %use, <4 x float> %texel, <4 x float> %asked
  store <4 x float> %result, ptr addrspace(1) %out, align 16
  ret void
}

; the same with an address variable, which a member is loaded and stored through
define void @undefined_address(ptr addrspace(1) %a, ptr addrspace(2) %choice, ptr addrspace(1) %out) {
  %constants = alloca ptr addrspace(2), align 8
  %results = alloca ptr addrspace(1), align 8
  %from = load ptr addrspace(2), ptr %constants, align 8
  %to = load ptr addrspace(1), ptr %results, align 8
  %c = load i32, ptr addrspace(2) %choice, align 4
  %member = getelementptr inbounds <4 x float>, ptr addrspace(2) %from, i32 %c
  %undefined = load <4 x float>, ptr addrspace(2) %member, align 16
  %nowhere = getelementptr inbounds <4 x float>, ptr addrspace(1) %to, i32 %c
  store <4 x float> %undefined, ptr addrspace(1) %nowhere, align 16
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %a, <2 x i32> zeroinitializer, i32 0)
  %use = icmp ne i32 %c, 0
  %result = select i1 %use, <4 x float> %texel, <4 x float> %undefined
  store <4 x float> %result, ptr addrspace(1) %out, align 16
  ret void
}

!air.kernel = !{!0, !1}
!0 = !{ptr @undefined_texture, !3, !4}
!1 = !{ptr @undefined_address, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"a"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"choice"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
)";

}

// runs both kernels with each choice; Example (#bybylang): for name in kernels { for choice in [1, 0] { out = run(name, choice); if choice { check out == texel } } }
int main(int argc, char** argv) {
	return AirTest::run([&](AirTest::Device& gpu) {
		const std::array<float, 4> texel { 1, 2, 3, 4 };
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, 1, 1, false);
		descriptor.usage = Indium::TextureUsage::ShaderRead | Indium::TextureUsage::ShaderWrite;
		auto texture = gpu.device->newTexture(descriptor);
		texture->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, texel.data(), sizeof(texel));

		const std::vector<std::string> names { "undefined_texture", "undefined_address" };
		auto library = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, names, argc > 1 ? argv[1] : nullptr);
		for (const auto& name: names) {
			for (uint32_t choice: { 1u, 0u }) {
				auto in = gpu.device->newBuffer(&choice, sizeof(choice), Indium::ResourceOptions::StorageModeShared);
				auto out = gpu.device->newBuffer(sizeof(texel), Indium::ResourceOptions::StorageModeShared);
				std::memset(out->contents(), 0xa5, sizeof(texel));
				auto command = gpu.queue->commandBuffer();
				auto encoder = command->computeCommandEncoder();
				encoder->setComputePipelineState(gpu.device->newComputePipelineState(library->newFunction(name)));
				encoder->setTexture(texture, 0);
				encoder->setBuffer(in, 0, 0);
				encoder->setBuffer(out, 0, 1);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { 1, 1, 1 });
				encoder->endEncoding();
				gpu.complete(command);
				if (choice && std::memcmp(out->contents(), texel.data(), sizeof(texel)) != 0) {
					throw std::runtime_error(name + " did not give the texel of the bound texture");
				}
			}
			std::printf("PASS %s\n", name.c_str());
		}
	});
}
