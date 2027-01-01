// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// read() of depth2d and depth2d_array: the texel, the layer and the level it names, as a single float.

#include "../air-function-test.hpp"
#include "../air-authored-test.hpp"

#include <array>

namespace {

const char* source = R"(
declare ptr addrspace(2) @air.get_read_sampler()
declare float @air.read_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x i32>, <2 x i32>, i32, i32)
declare float @air.read_depth_2d_array.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x i32>, i32, <2 x i32>, i32, i32)

define void @flat(ptr addrspace(1) %t, ptr addrspace(1) %out, <2 x i32> %gid) {
  %s = call ptr addrspace(2) @air.get_read_sampler()
  %value = call float @air.read_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) %s, i32 1, <2 x i32> %gid, <2 x i32> zeroinitializer, i32 0, i32 1)
  call void @keep(ptr addrspace(1) %out, <2 x i32> %gid, float %value)
  ret void
}

define void @layered(ptr addrspace(1) %t, ptr addrspace(1) %out, <2 x i32> %gid) {
  %s = call ptr addrspace(2) @air.get_read_sampler()
  %value = call float @air.read_depth_2d_array.f32(ptr addrspace(1) %t, ptr addrspace(2) %s, i32 1, <2 x i32> %gid, i32 1, <2 x i32> zeroinitializer, i32 0, i32 1)
  call void @keep(ptr addrspace(1) %out, <2 x i32> %gid, float %value)
  ret void
}

define internal void @keep(ptr addrspace(1) %out, <2 x i32> %gid, float %value) alwaysinline {
  %x = extractelement <2 x i32> %gid, i32 0
  %y = extractelement <2 x i32> %gid, i32 1
  %row = mul i32 %y, 2
  %i = add i32 %row, %x
  %to = getelementptr inbounds float, ptr addrspace(1) %out, i32 %i
  store float %value, ptr addrspace(1) %to, align 4
  ret void
}

!air.kernel = !{!0, !1}
!0 = !{ptr @flat, !2, !3}
!1 = !{ptr @layered, !2, !4}
!2 = !{}
!3 = !{!5, !7, !8}
!4 = !{!6, !7, !8}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d<float, sample>", !"air.arg_name", !"t"}
!6 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d_array<float, sample>", !"air.arg_name", !"t"}
!7 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!8 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}
)";

using Texels = std::array<float, 4>;

}

// reads a flat and a layered depth texture back; Example (#bybylang): for layered in [no, yes] { check run(texture(layered)) == layers[layered] }
int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		const Texels layers[2] = { { 0.0f, 0.25f, 0.5f, 1.0f }, { 0.75f, 0.125f, 0.625f, 0.375f } };
		for (bool layered: { false, true }) {
			const std::string name = layered ? "layered" : "flat";
			auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::Depth32Float, 2, 2, false);
			descriptor.usage = Indium::TextureUsage::ShaderRead;
			if (layered) {
				descriptor.textureType = Indium::TextureType::e2DArray;
				descriptor.arrayLength = 2;
			}
			auto texture = gpu.device->newTexture(descriptor);
			for (size_t layer = 0; layer < (layered ? 2 : 1); ++layer) {
				texture->replaceRegion(Indium::Region::make2D(0, 0, 2, 2), 0, layer, layers[layer].data(), 2 * sizeof(float), sizeof(Texels));
			}
			auto library = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, { name });
			auto out = gpu.device->newBuffer(sizeof(Texels), Indium::ResourceOptions::StorageModeShared);
			std::memset(out->contents(), 0xa5, sizeof(Texels));
			auto command = gpu.queue->commandBuffer();
			auto encoder = command->computeCommandEncoder();
			encoder->setComputePipelineState(gpu.device->newComputePipelineState(library->newFunction(name)));
			encoder->setTexture(texture, 0);
			encoder->setBuffer(out, 0, 0);
			encoder->dispatchThreads({ 2, 2, 1 }, { 1, 1, 1 });
			encoder->endEncoding();
			gpu.complete(command);
			if (std::memcmp(out->contents(), layers[layered].data(), sizeof(Texels)) != 0) {
				auto got = static_cast<const float*>(out->contents());
				std::fprintf(stderr, "%s: got %g %g %g %g\n", name.c_str(), got[0], got[1], got[2], got[3]);
				throw std::runtime_error("read() of a depth texture is not what it holds");
			}
			std::printf("PASS %s\n", name.c_str());
		}
	});
}
