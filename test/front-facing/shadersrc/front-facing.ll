; Copyright (C) 2026 Lubos Dolezel
;
; A vertex function that covers the render target with one triangle, and fragment functions that colour a
; fragment by the front_facing argument: green for a front face, red for a back face. byte_front_facing takes
; the argument as an i8 and tests its low bit; bool_front_facing takes it as an i1.
source_filename = "front-facing"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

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

define <4 x float> @byte_front_facing(i8 %front) {
entry:
  %bit = and i8 %front, 1
  %isFront = icmp ne i8 %bit, 0
  %color = select i1 %isFront, <4 x float> <float 0.000000e+00, float 1.000000e+00, float 0.000000e+00, float 1.000000e+00>, <4 x float> <float 1.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>
  ret <4 x float> %color
}

define <4 x float> @bool_front_facing(i1 %front) {
entry:
  %color = select i1 %front, <4 x float> <float 0.000000e+00, float 1.000000e+00, float 0.000000e+00, float 1.000000e+00>, <4 x float> <float 1.000000e+00, float 0.000000e+00, float 0.000000e+00, float 1.000000e+00>
  ret <4 x float> %color
}

!air.vertex = !{!0}
!air.fragment = !{!5, !10}

!0 = !{ptr @cover, !1, !3}
!1 = !{!2}
!2 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!3 = !{!4}
!4 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
!5 = !{ptr @byte_front_facing, !6, !8}
!6 = !{!7}
!7 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!8 = !{!9}
!9 = !{i32 0, !"air.front_facing", !"air.arg_type_name", !"bool", !"air.arg_name", !"front"}
!10 = !{ptr @bool_front_facing, !6, !8}
