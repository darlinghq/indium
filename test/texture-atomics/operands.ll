; Copyright (C) 2026 Lubos Dolezel

target datalayout = "e-p:64:64-p1:64:64-i64:64"

declare <4 x i32> @air.atomic_fetch_add_explicit_texture_2d.u.v4i32(ptr addrspace(1), <2 x i32>, <2 x i32>, <4 x i32>, i32, i32)
declare <4 x i32> @air.read_texture_2d.u.v4i32(ptr addrspace(1), <2 x i32>, i32)
declare void @air.write_texture_2d.u.v4i32(ptr addrspace(1), <2 x i32>, <4 x i32>, i32)

define void @array_atomic(ptr byval([2 x ptr addrspace(1)]) %images, ptr addrspace(1) %result) {
  %at = getelementptr [2 x ptr addrspace(1)], ptr %images, i64 0, i64 1
  %texture = load ptr addrspace(1), ptr %at, align 8
  %old = call <4 x i32> @air.atomic_fetch_add_explicit_texture_2d.u.v4i32(ptr addrspace(1) %texture, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, <4 x i32> <i32 7, i32 0, i32 0, i32 0>, i32 0, i32 3)
  %scalar = extractelement <4 x i32> %old, i32 0
  store i32 %scalar, ptr addrspace(1) %result, align 4
  ret void
}

define void @mixed_atomic(ptr addrspace(1) %texture, ptr addrspace(1) %result) {
  call void @air.write_texture_2d.u.v4i32(ptr addrspace(1) %texture, <2 x i32> zeroinitializer, <4 x i32> <i32 13, i32 0, i32 0, i32 0>, i32 0)
  %old = call <4 x i32> @air.atomic_fetch_add_explicit_texture_2d.u.v4i32(ptr addrspace(1) %texture, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, <4 x i32> <i32 7, i32 0, i32 0, i32 0>, i32 0, i32 3)
  %read = call <4 x i32> @air.read_texture_2d.u.v4i32(ptr addrspace(1) %texture, <2 x i32> zeroinitializer, i32 0)
  %first = extractelement <4 x i32> %old, i32 0
  %second = extractelement <4 x i32> %read, i32 0
  %next = getelementptr i32, ptr addrspace(1) %result, i32 1
  store i32 %first, ptr addrspace(1) %result, align 4
  store i32 %second, ptr addrspace(1) %next, align 4
  ret void
}

define internal i32 @atomic_helper(ptr addrspace(1) %texture) noinline {
  %old = call <4 x i32> @air.atomic_fetch_add_explicit_texture_2d.u.v4i32(ptr addrspace(1) %texture, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, <4 x i32> <i32 7, i32 0, i32 0, i32 0>, i32 0, i32 3)
  %scalar = extractelement <4 x i32> %old, i32 0
  ret i32 %scalar
}

define void @helper_atomic(ptr addrspace(1) %texture, ptr addrspace(1) %result) {
  %old = call i32 @atomic_helper(ptr addrspace(1) %texture)
  store i32 %old, ptr addrspace(1) %result, align 4
  ret void
}

%Arguments = type { ptr addrspace(1) }

define void @heap_atomic(ptr addrspace(2) %arguments, ptr addrspace(1) %result) {
  %address = getelementptr %Arguments, ptr addrspace(2) %arguments, i32 0, i32 0
  %texture = load ptr addrspace(1), ptr addrspace(2) %address, align 8
  %old = call <4 x i32> @air.atomic_fetch_add_explicit_texture_2d.u.v4i32(ptr addrspace(1) %texture, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, <4 x i32> <i32 7, i32 0, i32 0, i32 0>, i32 0, i32 3)
  %scalar = extractelement <4 x i32> %old, i32 0
  store i32 %scalar, ptr addrspace(1) %result, align 4
  ret void
}

define void @read_components(ptr addrspace(1) %image, ptr addrspace(1) %result, i32 %x) {
  %coord = insertelement <2 x i32> zeroinitializer, i32 %x, i32 0
  %rgba = call <4 x i32> @air.read_texture_2d.u.v4i32(ptr addrspace(1) %image, <2 x i32> %coord, i32 0)
  %rg = shufflevector <4 x i32> %rgba, <4 x i32> poison, <2 x i32> <i32 0, i32 1>
  %address = getelementptr <2 x i32>, ptr addrspace(1) %result, i32 %x
  store <2 x i32> %rg, ptr addrspace(1) %address, align 8
  ret void
}

!air.kernel = !{!0, !1, !2, !3, !14}
!0 = !{ptr @array_atomic, !4, !5}
!1 = !{ptr @mixed_atomic, !4, !6}
!2 = !{ptr @helper_atomic, !4, !6}
!3 = !{ptr @heap_atomic, !4, !7}
!4 = !{}
!5 = !{!8, !10}
!6 = !{!9, !10}
!7 = !{!11, !10}
!8 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 2, !"air.read_write", !"air.arg_type_name", !"array<texture2d<uint, read_write>, 2>", !"air.arg_name", !"textures"}
!9 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<uint, read_write>", !"air.arg_name", !"texture"}
!10 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"result"}
!11 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 8, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !12, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Arguments", !"air.arg_name", !"arguments"}
!12 = !{i32 0, i32 8, i32 0, !"texture2d<uint, read_write>", !"image", !"air.indirect_argument", !13}
!13 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<uint, read_write>", !"air.arg_name", !"image"}

!14 = !{ptr @read_components, !4, !15}
!15 = !{!16, !17, !18}
!16 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<uint, read>", !"air.arg_name", !"image"}
!17 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"uint2", !"air.arg_name", !"result"}
!18 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"x"}
