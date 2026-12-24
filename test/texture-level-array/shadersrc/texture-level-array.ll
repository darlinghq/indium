; Copyright (C) 2026 Lubos Dolezel
;
; A kernel that halves a writable texture into its next level: it reads the texel at (x, y) of a level only known
; when it runs and writes it at (x / 2, y / 2) of the level after, so the texture is bound with an image per level.
; The first thread also stores the number of levels and the width and height of the level it read.
source_filename = "texture-level-array"
target triple = "air64-apple-macosx14.0.0"

declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32)
declare i32 @air.get_width_texture_2d(ptr addrspace(1), i32)
declare i32 @air.get_height_texture_2d(ptr addrspace(1), i32)
declare i32 @air.get_num_mip_levels_texture_2d(ptr addrspace(1))

define void @halve(ptr addrspace(1) %image, ptr addrspace(2) %levelBuffer, ptr addrspace(1) %out, <2 x i32> %position) {
entry:
  %level = load i32, ptr addrspace(2) %levelBuffer, align 4
  %texel = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %position, i32 %level)
  %half = lshr <2 x i32> %position, <i32 1, i32 1>
  %next = add i32 %level, 1
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> %half, <4 x float> %texel, i32 %next)
  %x = extractelement <2 x i32> %position, i32 0
  %y = extractelement <2 x i32> %position, i32 1
  %xy = or i32 %x, %y
  %first = icmp eq i32 %xy, 0
  br i1 %first, label %report, label %done

report:
  %levels = call i32 @air.get_num_mip_levels_texture_2d(ptr addrspace(1) %image)
  %width = call i32 @air.get_width_texture_2d(ptr addrspace(1) %image, i32 %level)
  %height = call i32 @air.get_height_texture_2d(ptr addrspace(1) %image, i32 %level)
  store i32 %levels, ptr addrspace(1) %out, align 4
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 1
  store i32 %width, ptr addrspace(1) %o1, align 4
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 2
  store i32 %height, ptr addrspace(1) %o2, align 4
  br label %done

done:
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @halve, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"image"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_name", !"uint", !"air.arg_name", !"level"}
!5 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"position"}
