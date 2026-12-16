; Copyright (C) 2026 Lubos Dolezel
;
; Exercise unsigned 16-bit texel positions and a layer with a different width.
source_filename = "narrow-texel-indices"
target triple = "air64-apple-macosx10.15.0"

declare <4 x float> @air.read_texture_2d_array.v4f32(ptr addrspace(1), <2 x i16>, i16)
declare void @air.write_texture_2d_array.v4f32(ptr addrspace(1), <2 x i16>, i32, <4 x float>, i32)
declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i16>, i16)

define void @narrow_texel_indices(ptr addrspace(1) %image, ptr addrspace(2) %positions, ptr addrspace(1) %sampled) {
entry:
  %wide = load <2 x i32>, ptr addrspace(2) %positions, align 8
  %xy = trunc <2 x i32> %wide to <2 x i16>
  %layer = extractelement <2 x i16> %xy, i32 1
  %pixel = call <4 x float> @air.read_texture_2d_array.v4f32(ptr addrspace(1) %image, <2 x i16> %xy, i16 %layer)
  %mip = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %sampled, <2 x i16> %xy, i16 %layer)
  %sum = fadd <4 x float> %pixel, %mip
  call void @air.write_texture_2d_array.v4f32(ptr addrspace(1) %image, <2 x i16> %xy, i32 1, <4 x float> %sum, i32 0)
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @narrow_texel_indices, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d_array<float, read_write>", !"air.arg_name", !"image"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_name", !"uint2", !"air.arg_name", !"positions"}
!5 = !{i32 2, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"sampled"}
