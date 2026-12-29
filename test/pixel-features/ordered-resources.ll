; Copyright (C) 2026 Lubos Dolezel
; Authored AIR for one exact read-modify-write of the image and all four buffer words per fragment.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v96:128:128-v128:128:128-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

%Counts = type { i32, i32, i32 }

define void @update(<4 x float> %position, ptr addrspace(1) %counts, ptr addrspace(1) %image) {
entry:
  %px = extractelement <4 x float> %position, i32 0
  %py = extractelement <4 x float> %position, i32 1
  %x = fptoui float %px to i32
  %y = fptoui float %py to i32
  %row = mul i32 %y, 8
  %index = add i32 %row, %x
  %wide = zext i32 %index to i64
  ; the scalar is reached by address arithmetic, the first record member through a helper
  %base = ptrtoint ptr addrspace(1) %counts to i64
  %offset = shl i64 %wide, 2
  %address = add i64 %base, %offset
  %scalar.ptr = inttoptr i64 %address to ptr addrspace(1)
  %scalar = load i32, ptr addrspace(1) %scalar.ptr, align 4
  %scalar.next = add i32 %scalar, 1
  store i32 %scalar.next, ptr addrspace(1) %scalar.ptr, align 4
  %records = getelementptr inbounds i32, ptr addrspace(1) %counts, i64 64
  %slot = getelementptr inbounds %Counts, ptr addrspace(1) %records, i64 %wide
  %b.ptr = getelementptr inbounds %Counts, ptr addrspace(1) %slot, i32 0, i32 0
  call void @add_two(ptr addrspace(1) %b.ptr)
  %c.ptr = getelementptr inbounds %Counts, ptr addrspace(1) %slot, i32 0, i32 1
  %c = load i32, ptr addrspace(1) %c.ptr, align 4
  %c.next = add i32 %c, 3
  store i32 %c.next, ptr addrspace(1) %c.ptr, align 4
  %d.ptr = getelementptr inbounds %Counts, ptr addrspace(1) %slot, i32 0, i32 2
  %d = load i32, ptr addrspace(1) %d.ptr, align 4
  %d.next = add i32 %d, 4
  store i32 %d.next, ptr addrspace(1) %d.ptr, align 4
  %coord.x = insertelement <2 x i32> poison, i32 %x, i32 0
  %coord = insertelement <2 x i32> %coord.x, i32 %y, i32 1
  %sampler = call ptr addrspace(2) @air.get_read_sampler()
  %read = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %image, ptr addrspace(2) %sampler, <2 x i32> %coord, <2 x i32> zeroinitializer, i32 0, i32 3)
  %texel = extractvalue { <4 x float>, i8 } %read, 0
  %next = fadd <4 x float> %texel, <float 5.0, float 5.0, float 5.0, float 5.0>
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %coord, <4 x float> %next, i32 0, i32 3)
  ret void
}

define internal void @add_two(ptr addrspace(1) %member) {
entry:
  %value = load i32, ptr addrspace(1) %member, align 4
  %next = add i32 %value, 2
  store i32 %next, ptr addrspace(1) %member, align 4
  ret void
}

declare ptr addrspace(2) @air.get_read_sampler()
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)

!air.fragment = !{!0}
!0 = !{ptr @update, !1, !2}
!1 = !{}
!2 = !{!3, !4, !6}
!3 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.raster_order_group", i32 0, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"counts"}
!6 = !{i32 2, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.raster_order_group", i32 1, !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"image"}
