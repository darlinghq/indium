; Copyright (C) 2026 Lubos Dolezel

target triple = "air64-apple-macosx"
%Settings = type { float, i32 }

declare float @configured.MTL_VISIBLE_FN_REF(float, ptr addrspace(2))

define void @callSettings(ptr addrspace(1) %out, ptr addrspace(2) %settings, i32 %at) {
entry:
  %index = zext i32 %at to i64
  %floatIndex = uitofp i32 %at to float
  %value = call float @configured.MTL_VISIBLE_FN_REF(float %floatIndex, ptr addrspace(2) %settings)
  %element = getelementptr float, ptr addrspace(1) %out, i64 %index
  store float %value, ptr addrspace(1) %element, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @callSettings, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"Settings", !"air.arg_name", !"settings"}
!5 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"at"}

declare float @combined.MTL_VISIBLE_FN_REF(float, float)

define <4 x float> @cover(i32 %vertex) {
entry:
  %right = icmp eq i32 %vertex, 1
  %bottom = icmp eq i32 %vertex, 2
  %x = select i1 %right, float 3.0, float -1.0
  %y = select i1 %bottom, float 3.0, float -1.0
  %first = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
  %position = insertelement <4 x float> %first, float %y, i32 1
  ret <4 x float> %position
}

define <4 x float> @stitchedColor() {
entry:
  %red = call float @combined.MTL_VISIBLE_FN_REF(float 1.0, float 0.125)
  %color = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %red, i32 0
  ret <4 x float> %color
}

!air.vertex = !{!6}
!air.fragment = !{!11}
!6 = !{ptr @cover, !7, !9}
!7 = !{!8}
!8 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!9 = !{!10}
!10 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vertex"}
!11 = !{ptr @stitchedColor, !12, !1}
!12 = !{!13}
!13 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
