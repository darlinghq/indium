; Copyright (C) 2026 Lubos Dolezel
;
; A vertex function that covers the render target with one triangle, and fragment functions that discard some
; fragments in a block that ends in unreachable and colour the others green:
;   simple: discards where x < 8
;   nested: discards where x < 8 and y < 8, from a selection nested in another that merges with its other path;
;           where x < 8 and y >= 8 the green is 0.25
;   inloop: discards from inside a loop over i = 0..3 where i > x, that is where x < 3
source_filename = "discard-unreachable"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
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

declare void @air.discard_fragment()

define <4 x float> @simple(<4 x float> %pos) {
entry:
  %x = extractelement <4 x float> %pos, i32 0
  %c = fcmp olt float %x, 8.0
  br i1 %c, label %kill, label %cont
kill:
  call void @air.discard_fragment()
  unreachable
cont:
  ret <4 x float> <float 0.0, float 1.0, float 0.0, float 1.0>
}

define <4 x float> @nested(<4 x float> %pos) {
entry:
  %x = extractelement <4 x float> %pos, i32 0
  %y = extractelement <4 x float> %pos, i32 1
  %c = fcmp olt float %x, 8.0
  br i1 %c, label %inner, label %cont
inner:
  %d = fcmp olt float %y, 8.0
  br i1 %d, label %kill, label %other
kill:
  call void @air.discard_fragment()
  unreachable
other:
  br label %cont
cont:
  %g = phi float [ 1.0, %entry ], [ 0.25, %other ]
  %r = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %g, i32 1
  ret <4 x float> %r
}

define <4 x float> @inloop(<4 x float> %pos) {
entry:
  %x = extractelement <4 x float> %pos, i32 0
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  %f = sitofp i32 %i to float
  %c = fcmp ogt float %f, %x
  br i1 %c, label %kill, label %latch
kill:
  call void @air.discard_fragment()
  unreachable
latch:
  %next = add i32 %i, 1
  %done = icmp eq i32 %next, 4
  br i1 %done, label %exit, label %loop
exit:
  ret <4 x float> <float 0.0, float 1.0, float 0.0, float 1.0>
}

!air.vertex = !{!10}
!air.fragment = !{!0, !5, !6}
!0 = !{ptr @simple, !1, !3}
!1 = !{!2}
!2 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!3 = !{!4}
!4 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!5 = !{ptr @nested, !1, !3}
!6 = !{ptr @inloop, !1, !3}
!10 = !{ptr @cover, !11, !13}
!11 = !{!12}
!12 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!13 = !{!14}
!14 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
