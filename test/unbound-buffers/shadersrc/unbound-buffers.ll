; Copyright (C) 2026 Lubos Dolezel
;
; A kernel that reads a device buffer and writes what it read to a texture. The test binds only the texture,
; so no buffer at all is bound for the dispatch.
source_filename = "unbound-buffers"
target triple = "air64-apple-macosx10.15.0"

declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32)

define void @read_unbound_buffer(ptr addrspace(1) %values, ptr addrspace(1) %out) {
entry:
  %second = getelementptr inbounds i32, ptr addrspace(1) %values, i64 2
  %value = load i32, ptr addrspace(1) %second, align 4
  %red = uitofp i32 %value to float
  %color = insertelement <4 x float> <float 0.0, float 0.25, float 0.5, float 1.0>, float %red, i32 0
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %out, <2 x i32> zeroinitializer, <4 x float> %color, i32 0)
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @read_unbound_buffer, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"values"}
!4 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"out"}
