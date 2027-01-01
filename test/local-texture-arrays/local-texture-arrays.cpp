// Made by Lê Đình Quốc Hưng @bobbyshop-vui
//
// Arrays of textures and samplers that a function makes from its arguments and takes an element of at run time:
//   texture2d<float> textures[] = { a, b }; textures[index].read(...)
// - `pick` has the array alone, `member` has it in a structure behind another texture, `replace` stores an element at run
//   time as well, `repeat` reads an element per iteration of a loop, and `sampled` picks a sampler.

#include "../air-function-test.hpp"
#include "../air-authored-test.hpp"

#include <array>

namespace {

const char* source = R"(
declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)
declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)

define void @pick(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(2) %s0, ptr addrspace(2) %s1, ptr addrspace(2) %in, ptr addrspace(1) %out) {
  %textures = alloca [2 x ptr addrspace(1)], align 8
  %second = getelementptr inbounds [2 x ptr addrspace(1)], ptr %textures, i64 0, i64 1
  store ptr addrspace(1) %a, ptr %textures, align 8
  store ptr addrspace(1) %b, ptr %second, align 8
  %index = load i32, ptr addrspace(2) %in, align 4
  %wide = zext i32 %index to i64
  %element = getelementptr inbounds [2 x ptr addrspace(1)], ptr %textures, i64 0, i64 %wide
  %t = load ptr addrspace(1), ptr %element, align 8
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  ret void
}

define void @member(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(2) %s0, ptr addrspace(2) %s1, ptr addrspace(2) %in, ptr addrspace(1) %out) {
  %layers = alloca { ptr addrspace(1), [2 x ptr addrspace(1)] }, align 8
  %array = getelementptr inbounds { ptr addrspace(1), [2 x ptr addrspace(1)] }, ptr %layers, i64 0, i32 1
  %second = getelementptr inbounds [2 x ptr addrspace(1)], ptr %array, i64 0, i64 1
  store ptr addrspace(1) %b, ptr %layers, align 8
  store ptr addrspace(1) %a, ptr %array, align 8
  store ptr addrspace(1) %b, ptr %second, align 8
  %index = load i32, ptr addrspace(2) %in, align 4
  %element = getelementptr inbounds [2 x ptr addrspace(1)], ptr %array, i64 0, i32 %index
  %t = load ptr addrspace(1), ptr %element, align 8
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  ret void
}

; both elements are a, then the one at the index becomes b, and the first is read
define void @replace(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(2) %s0, ptr addrspace(2) %s1, ptr addrspace(2) %in, ptr addrspace(1) %out) {
  %textures = alloca [2 x ptr addrspace(1)], align 8
  %second = getelementptr inbounds [2 x ptr addrspace(1)], ptr %textures, i64 0, i64 1
  store ptr addrspace(1) %a, ptr %textures, align 8
  store ptr addrspace(1) %a, ptr %second, align 8
  %index = load i32, ptr addrspace(2) %in, align 4
  %other = xor i32 %index, 1
  %element = getelementptr inbounds [2 x ptr addrspace(1)], ptr %textures, i64 0, i32 %other
  store ptr addrspace(1) %b, ptr %element, align 8
  %t = load ptr addrspace(1), ptr %textures, align 8
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  ret void
}

; the last of the textures 1, ..., index + 2, each modulo 2, which is the one at the index
define void @repeat(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(2) %s0, ptr addrspace(2) %s1, ptr addrspace(2) %in, ptr addrspace(1) %out) {
entry:
  %textures = alloca [2 x ptr addrspace(1)], align 8
  %second = getelementptr inbounds [2 x ptr addrspace(1)], ptr %textures, i64 0, i64 1
  store ptr addrspace(1) %a, ptr %textures, align 8
  store ptr addrspace(1) %b, ptr %second, align 8
  %index = load i32, ptr addrspace(2) %in, align 4
  %last = add i32 %index, 2
  br label %loop
loop:
  %i = phi i32 [ 1, %entry ], [ %next, %loop ]
  %odd = and i32 %i, 1
  %element = getelementptr inbounds [2 x ptr addrspace(1)], ptr %textures, i64 0, i32 %odd
  %t = load ptr addrspace(1), ptr %element, align 8
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0)
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  %next = add i32 %i, 1
  %done = icmp eq i32 %i, %last
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; outside the texture: one sampler repeats it, the other gives the border, 0
define void @sampled(ptr addrspace(1) %a, ptr addrspace(1) %b, ptr addrspace(2) %s0, ptr addrspace(2) %s1, ptr addrspace(2) %in, ptr addrspace(1) %out) {
  %samplers = alloca [2 x ptr addrspace(2)], align 8
  %second = getelementptr inbounds [2 x ptr addrspace(2)], ptr %samplers, i64 0, i64 1
  store ptr addrspace(2) %s0, ptr %samplers, align 8
  store ptr addrspace(2) %s1, ptr %second, align 8
  %index = load i32, ptr addrspace(2) %in, align 4
  %element = getelementptr inbounds [2 x ptr addrspace(2)], ptr %samplers, i64 0, i32 %index
  %s = load ptr addrspace(2), ptr %element, align 8
  %result = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %a, ptr addrspace(2) %s, <2 x float> <float 2.5, float 2.5>, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %texel = extractvalue { <4 x float>, i8 } %result, 0
  store <4 x float> %texel, ptr addrspace(1) %out, align 16
  ret void
}

!air.kernel = !{!0, !1, !2, !3, !4}
!0 = !{ptr @pick, !5, !6}
!1 = !{ptr @member, !5, !6}
!2 = !{ptr @replace, !5, !6}
!3 = !{ptr @repeat, !5, !6}
!4 = !{ptr @sampled, !5, !6}
!5 = !{}
!6 = !{!7, !8, !9, !10, !11, !12}
!7 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"a"}
!8 = !{i32 1, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"b"}
!9 = !{i32 2, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s0"}
!10 = !{i32 3, !"air.sampler", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s1"}
!11 = !{i32 4, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"index"}
!12 = !{i32 5, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
)";

using Texel = std::array<float, 4>;

}

// runs each kernel with index 0 and 1 and compares the texel; Example (#bybylang): for case in cases { for index in [0, 1] { check run(case.name, index) == case.expected[index] } }
int main() {
	return AirTest::run([](AirTest::Device& gpu) {
		const Texel texels[2] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 } };
		const Texel border { 0, 0, 0, 0 };
		auto descriptor = Indium::TextureDescriptor::texture2DDescriptor(Indium::PixelFormat::RGBA32Float, 1, 1, false);
		descriptor.usage = Indium::TextureUsage::ShaderRead;
		std::shared_ptr<Indium::Texture> textures[2];
		for (size_t i = 0; i < 2; ++i) {
			textures[i] = gpu.device->newTexture(descriptor);
			textures[i]->replaceRegion(Indium::Region::make2D(0, 0, 1, 1), 0, texels[i].data(), sizeof(Texel));
		}
		Indium::SamplerDescriptor repeats;
		repeats.sAddressMode = repeats.tAddressMode = Indium::SamplerAddressMode::Repeat;
		Indium::SamplerDescriptor clamps;
		clamps.sAddressMode = clamps.tAddressMode = Indium::SamplerAddressMode::ClampToZero;

		const struct { const char* name; Texel expected[2]; } cases[] = {
			{ "pick", { texels[0], texels[1] } },
			{ "member", { texels[0], texels[1] } },
			{ "replace", { texels[0], texels[1] } },
			{ "repeat", { texels[0], texels[1] } },
			{ "sampled", { texels[0], border } },
		};
		bool failed = false;
		for (const auto& test: cases) {
			auto library = AirTest::authoredLibrary(gpu.device, source, Iridium::AIR::Function::Type::Kernel, { test.name });
			auto pipeline = gpu.device->newComputePipelineState(library->newFunction(test.name));
			for (uint32_t index: { 0u, 1u }) {
				auto in = gpu.device->newBuffer(&index, sizeof(index), Indium::ResourceOptions::StorageModeShared);
				auto out = gpu.device->newBuffer(sizeof(Texel), Indium::ResourceOptions::StorageModeShared);
				std::memset(out->contents(), 0xa5, sizeof(Texel));
				auto command = gpu.queue->commandBuffer();
				auto encoder = command->computeCommandEncoder();
				encoder->setComputePipelineState(pipeline);
				encoder->setTexture(textures[0], 0);
				encoder->setTexture(textures[1], 1);
				encoder->setSamplerState(gpu.device->newSamplerState(repeats), 0);
				encoder->setSamplerState(gpu.device->newSamplerState(clamps), 1);
				encoder->setBuffer(in, 0, 0);
				encoder->setBuffer(out, 0, 1);
				encoder->dispatchThreadgroups({ 1, 1, 1 }, { 1, 1, 1 });
				encoder->endEncoding();
				gpu.complete(command);
				Texel got;
				std::memcpy(got.data(), out->contents(), sizeof(got));
				bool same = got == test.expected[index];
				std::printf("%s %s with index %u: %g %g %g %g\n", same ? "PASS" : "FAIL", test.name, index, got[0], got[1], got[2], got[3]);
				failed = failed || !same;
			}
		}
		if (failed) {
			throw std::runtime_error("an element of an array was not the one at the index");
		}
	});
}
