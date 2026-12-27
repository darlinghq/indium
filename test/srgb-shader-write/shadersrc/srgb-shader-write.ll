; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for functions that write colour textures. See README.md.
source_filename = "srgb-shader-write"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32)
declare void @air.write_texture_2d.v4f16(ptr addrspace(1), <2 x i32>, <4 x half>, i32)
declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)

; image.write(color, gid)
define void @fill(ptr addrspace(1) %image, ptr addrspace(2) %color, <2 x i32> %gid) {
entry:
  %texel = load <4 x float>, ptr addrspace(2) %color, align 16
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %gid, <4 x float> %texel, i32 0)
  ret void
}

; the same through a texture2d<half, access::write>, bound at an index in another word of the flags
define void @fill_half(ptr addrspace(1) %image, ptr addrspace(2) %color, <2 x i32> %gid) {
entry:
  %wide = load <4 x float>, ptr addrspace(2) %color, align 16
  %texel = fptrunc <4 x float> %wide to <4 x half>
  call void @air.write_texture_2d.v4f16(ptr addrspace(1) %image, <2 x i32> %gid, <4 x half> %texel, i32 0)
  ret void
}

; image.write(color, gid, level)
define void @fill_level(ptr addrspace(1) %image, ptr addrspace(2) %color, ptr addrspace(2) %levels, <2 x i32> %gid) {
entry:
  %texel = load <4 x float>, ptr addrspace(2) %color, align 16
  %level = load i32, ptr addrspace(2) %levels, align 4
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %gid, <4 x float> %texel, i32 %level)
  ret void
}

; destination.write(source.read(gid * 2), gid)
define void @halve(ptr addrspace(1) %source, ptr addrspace(1) %destination, <2 x i32> %gid) {
entry:
  %from = shl <2 x i32> %gid, <i32 1, i32 1>
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %source, <2 x i32> %from, i32 0)
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %destination, <2 x i32> %gid, <4 x float> %texel, i32 0)
  ret void
}

; a triangle that covers the target: (-1, -1), (3, -1), (-1, 3)
define <4 x float> @cover(i32 %vid) {
entry:
  %is1 = icmp eq i32 %vid, 1
  %is2 = icmp eq i32 %vid, 2
  %x = select i1 %is1, float 3.000000e+00, float -1.000000e+00
  %y = select i1 %is2, float 3.000000e+00, float -1.000000e+00
  %p0 = insertelement <4 x float> <float 0.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>, float %x, i32 0
  %p1 = insertelement <4 x float> %p0, float %y, i32 1
  ret <4 x float> %p1
}

; image.write(color, uint2(position.xy))
define <4 x float> @fill_fragment(<4 x float> %position, ptr addrspace(1) %image, ptr addrspace(2) %color) {
entry:
  %texel = load <4 x float>, ptr addrspace(2) %color, align 16
  %xy = shufflevector <4 x float> %position, <4 x float> undef, <2 x i32> <i32 0, i32 1>
  %at = fptoui <2 x float> %xy to <2 x i32>
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %at, <4 x float> %texel, i32 0)
  ret <4 x float> <float 0.000000e+00, float 1.000000e+00, float 0.000000e+00, float 1.000000e+00>
}

!air.kernel = !{!0, !10, !20, !30}
!air.vertex = !{!40}
!air.fragment = !{!50}

!1 = !{}
!2 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!3 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}
!4 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"image"}

!0 = !{ptr @fill, !1, !5}
!5 = !{!4, !2, !3}

!10 = !{ptr @fill_half, !1, !11}
!11 = !{!12, !2, !3}
!12 = !{i32 0, !"air.texture", !"air.location_index", i32 37, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<half, write>", !"air.arg_name", !"image"}

!20 = !{ptr @fill_level, !1, !21}
!21 = !{!4, !2, !22, !23}
!22 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_name", !"uint", !"air.arg_name", !"level"}
!23 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}

!30 = !{ptr @halve, !1, !31}
!31 = !{!32, !33, !3}
!32 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"source"}
!33 = !{i32 1, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"destination"}

!40 = !{ptr @cover, !41, !43}
!41 = !{!42}
!42 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!43 = !{!44}
!44 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}

!50 = !{ptr @fill_fragment, !51, !53}
!51 = !{!52}
!52 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!53 = !{!54, !55, !56}
!54 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!55 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"image"}
!56 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
