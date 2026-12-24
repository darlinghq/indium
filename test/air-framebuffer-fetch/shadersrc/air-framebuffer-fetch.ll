; Copyright (C) 2026 Lubos Dolezel
;
; A vertex function that covers the render target with one triangle, and a fragment function that reads the colour
; already in attachment 0 at its pixel (an argument of kind air.render_target, Metal's [[color(0)]] input) and
; returns it with red and green swapped.
source_filename = "air-framebuffer-fetch"
target triple = "air64-apple-macosx14.0.0"

; vertices (-1, -1), (3, -1), (-1, 3)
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

define <4 x float> @swap(<4 x float> %pos, <4 x float> %dst) {
entry:
  %swapped = shufflevector <4 x float> %dst, <4 x float> poison, <4 x i32> <i32 1, i32 0, i32 2, i32 3>
  ret <4 x float> %swapped
}

!air.vertex = !{!10}
!air.fragment = !{!0}
!0 = !{ptr @swap, !1, !3}
!1 = !{!2}
!2 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!3 = !{!4, !5}
!4 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!5 = !{i32 1, !"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"dst"}
!10 = !{ptr @cover, !11, !13}
!11 = !{!12}
!12 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!13 = !{!14}
!14 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
